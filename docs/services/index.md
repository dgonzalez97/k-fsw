# Services<!-- {#services} -->

Start with the boot log. `@SERVICES ok failures=0` means the selected
services started successfully. If the node reports a failure, read the
preceding log lines.

| Task | Guide |
| --- | --- |
| Select services for a build | [Kconfig options](https://github.com/dgonzalez97/kfsw-services#readme) |
| Save settings and inspect flash | @ref persistence |
| Choose an interface or route | @ref communications |
| Collect telemetry in Yamcs | @ref ground |
| Update or recover an image | @ref firmware_update |
| Add a service client | @ref kfsw_services |

## Boot and readiness markers

Look for these markers after a reset. [Logging](#logging) explains the marker
format.

```text
@SERVICES ok failures=0
@BOOT sw=<image version> board=<board target> image=<application|golden> unit=<hardware id> reset=<flags> reset_rc=<result> reset_cause=<name>
@SOURCE <release commit or development>
@READY uptime_ms=<milliseconds>
```

- The image version is `git describe` of the `k-fsw` repository when the build
  is configured. `version` prints the same string.
- `image` is `golden` in the recovery image.
- `@SERVICES degraded failures=N` means N startup errors were recorded. Read the
  log lines before it.
- `@READY` marks the end of startup.
- Release builds set the version and source commit explicitly. See
  @ref development.

### Build revisions

```text
kfsw:~$ version
K-FSW: v1.0.4-77-g3516c1a
Revisions: app:3516c1a1 plat:049b7289 svc:ed838173 comms:b4289702 mod:ad39ef41 csp:d62491f5 param:c8a7c104
```

`boot_image` identifies the `k-fsw` revision. `boot_revisions` in table 32 also
lists the platform, services, communications, modules, libcsp and libparam
revisions, eight hex digits each. `status` prints them one a line. A trailing
`+` marks a repository with uncommitted changes at build time.

### Restart count

`boot_count` in table 32 counts restarts across the life of the node. After a new
flash or `param clear`, run `param save` once to start the count. Without a
snapshot every restart counts as the first.

### Image trials and reverts

Table 32 exposes read-only trial diagnostics. `version` prints them too.

| Offset | Parameter | Meaning |
| --- | --- | --- |
| `0x2c` | `boot_attempts` | Unconfirmed boots recorded for the running image; resets to zero on confirmation and saturates at `4294967294`. |
| `0x29` | `boot_revert_reason` | Last observed revert: 0 none, 1 unconfirmed image replaced with revert pending, 2 unconfirmed image replaced without an observed pending revert. |
| `0x2a` | `boot_trial_valid` | 1 when recovery and the current save succeeded; otherwise 0. |
| `0x3d` | `boot_trial_quarantined` | Rejected records moved to `/kfsw/boot-trial.bad` since startup; saturates at 255 and resets on reboot. |

The service identifies images by their signed SHA256 TLV and records each boot in
`/kfsw/boot-trial.dat` right after storage mounts. An interrupted write keeps the
previous record and can lose the latest increment. A boot that fails before the
record is written is not counted.

Confirming the running image resets the attempt count and keeps the revert
reason. A confirmation through `boot_confirmed` is saved at once. One through the
MCUboot shell is seen at the next startup.

| Condition | Result |
| --- | --- |
| Size, magic, field range or CRC check fails | The record moves to `/kfsw/boot-trial.bad`, replacing the previous rejected record. The error is logged once and `boot_trial_quarantined` increments. A fresh record starts at one for an unconfirmed image, or zero for a confirmed image |
| The file cannot be opened or read | The record stays because it may be sound. Diagnostics are invalid for that boot |
| The rename fails | The rejected record stays in place and the original load error is returned |
| No MCUboot (including native_sim), or image identity, storage, quarantine or saving fails | Attempts reads `4294967295`, reason `255` and validity 0 |
| Power cut between quarantine and the fresh save | `.bad` stays as evidence and the next boot starts a fresh record |

`tests/boot-diagnostics-restart.sh <zephyr.exe>` runs the native_sim ztest
image twice against the same flash file. Power-cut and MCUboot rollback have
not been tested on hardware.

## Housekeeping

Reports collect local and remote parameters. Run `hk show` to see attempts and
missed slots. A slow collection skips the missed slots and keeps its cadence.

| Limit | Default | Covers |
| --- | --- | --- |
| `CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE` | 64 descriptors on the NUCLEO-L496ZG | Each remote table used by a report |
| `CONFIG_KFSW_PARAM_LIST_TIMEOUT_MS` | 10 s | All remote lookups for one definition |
| `CONFIG_KFSW_HK_REMOTE_BUDGET_MS` | 1 s | One collection, including table reloads and value reads |

- If a remote node ignores the request for the report's tables, HK tries the older
  whole-node list, which must fit the same cache.
- The cache holds one node's tables. Reports that use several nodes, or tables
  that do not fit, list them again on every collection. Give those reports more
  time, especially on a slow link.
- Missing values stay zero and the sample is marked incomplete.
- Local callbacks and storage drivers need their own time limits.
- Redefining a report cancels a collection in progress.

With persistence enabled, report settings are saved on every change. Restoring
them keeps the existing sample files and sequence numbers.

| Condition | Result |
| --- | --- |
| A save fails | The shell says the change is only in RAM. Retry with `hk save` |
| The settings file is rejected | It is kept until a save replaces it |
| A saved report names a parameter this image no longer has | Only that report is left out. The log names it, `hk show` gives load error -116, and the file is kept until the next save |
| The store file of a report cannot be continued, for example after a value changed size | Reported the same way. The report comes back without its store, and the old samples stay until `hk store` starts a new file |
| A remote node later lists a value with another size | That value is left out and the sample is marked incomplete. Define the report again to read it |

Files saved before v1.2.5 need the remote node after a restart if they name one.

- Startup continues without their reports and `hk show` gives load error -11.
- Housekeeping asks that node once a minute until it answers.
- Changing or saving the settings before then replaces the old file.

An image older than v1.2.5 refuses and keeps a file that holds a report on
another node. Reports on local values load in both.

### Retrieval classes

A report carries a K-FSW retrieval class from 0 to 7. Lower classes come down
first. The default is 4, including for saved definitions of versions 1 and 2. The
class does not change collection.

Choose the class by the decision the operator must make.

| Class | Operational use |
| --- | --- |
| 0 | Survival: battery voltage and current, power-bus state. Decides whether to shed loads. |
| 1 | Fault diagnosis: reset cause, watchdog faults, safe mode, critical temperatures. Read before commanding recovery. |
| 2 | Whether recovery worked: power switches, subsystem health, command outcome. |
| 3 | Link and resource margins: radio errors, packet drops, free storage. |
| 4 | Routine platform telemetry; the default. |
| 5 | Payload status and recent science summaries. |
| 6 | Engineering trends: detailed temperatures, performance histories. |
| 7 | Bulk diagnostics and commissioning detail, while the configured history holds it. |

| Define | Command |
| --- | --- |
| Locally | `hk define 0 class=0 3:0` |
| Remotely (node 1, report 0) | `hk define 1 0 class=0 3:0` |

`class=N` precedes the entries, also in the `hk_define` command. A value above 7
is refused. Check the result with `hk show`. Read-only `hk_classes` (table 33,
offset `0x30`) holds one byte per report, 255 when undefined. HK persistence
saves the class in the version-3 settings snapshot.

Retrieval takes an eight-bit mask in which bit n selects class n.

| Mask | Selects |
| --- | --- |
| `0x01` | Survival telemetry |
| `0x0f` | Classes 0 to 3 |
| `0xff` | All eight |
| zero | Nothing |

For example, the ground bridge's `--class-mask 0x0f --count 12` asks for up to
twelve RAM samples from classes 0 to 3. Within a class the newest collection comes
first, even if UTC steps backwards. Count and starting age apply to the selected
stream.

On CSP port 14, the five-byte request is version, report, count, starting age
(big-endian u16). Class retrieval uses report 255 and adds the mask as a sixth
byte. Each reply packet holds one sample frame, and its report number identifies
the schema.

**Warning.** Replacing a definition, including its class, discards its RAM history,
removes its store file and cancels a collection in progress.

### Reading stored samples back

`hk store <report> <ms>` keeps samples in `/kfsw/hk/report<N>.bin`. Check them with
`hk stored <report>`. Each record has the version, report, sequence, collection
time, entry count, flags and values.

The file holds the last `CONFIG_KFSW_HK_STORE_CAPACITY` samples (256 by default)
and overwrites the oldest. Changing the interval of a running store keeps its
samples. Starting a stopped one begins a new file.

Each filter is optional and a zero means no bound.

| Filter | Selects |
| --- | --- |
| `from=<seq>` | records at or after that sequence |
| `to=<seq>` | records at or before it |
| `since=<seconds>` | records collected at or after that time |
| `until=<seconds>` | records collected at or before it |
| `skip=<flags>` | leaves out records carrying any of those flags |

Sequence numbers wrap at 16 bits, and a range across the wrap works.

`hk extract <report> <path> [filters]` writes the selected records to a file
for downlink. Put it under `/kfsw/hk` to download it directly.

```text
kfsw:~$ hk store 0 60000
kfsw:~$ hk extract 0 /kfsw/hk/pass.bin since=1790744000
kfsw-ops# ftp get 1 /hk/pass.bin /pass.bin
```

The file has a 20-byte header, then the records unchanged. The header holds
magic `KHKD`, version, report, record size, record count, the first and last
sequence, and a CRC32 over the whole file with those four bytes zeroed. The
ground decodes the records with its report definition. An interrupted extract
leaves the previous file.

- `-2` means the report has no store. Start one with an interval of at least
  `CONFIG_KFSW_HK_STORE_FLOOR_MS` (10000 ms by default).
- `-EAGAIN` means the ring moved during the extract. Run it again.

## File based operations

Upload a procedure and run it. On the node the file is in
`/kfsw/ftp/procedures`.

```text
ftp put 2 /procedures/check-in.txt /procedures/check-in.txt
fbo run check-in.txt
```

| Command | Effect |
| --- | --- |
| `fbo run <name>` | Runs the commands in a procedure file |
| `fbo status` | Shows what the run did |
| `fbo stop` | Ends the run |
| `fbo stop 2 <pin>` | Ends the run on node 2, also while it waits or refuses other commands |

`fbo stop` cannot stop a command that never returns. `reboot` can still restart
the node.

Comments count toward the file scan limit. An I/O error stops the procedure.
Examples to copy are in
[tests/procedures/examples](https://github.com/dgonzalez97/k-fsw/tree/main/tests/procedures/examples).

```text
on-error continue
noop
info
on-error stop
wait 1
if-event 9 9 skip
noop
```

| Line | Effect |
| --- | --- |
| `on-error` | Chooses whether a failed line stops the run |
| `wait` | Pauses |
| `if-event <source> <id> skip` | Skips the next line unless that event is in the event record |
| `wait-until <unix-seconds> <late-tolerance-seconds>` | Waits on the existing UTC clock |

There are no loops or jumps. After `ACCEPTED` the procedure continues at once, so
check the effect separately before relying on it.

`wait-until 1900000002 1` permits a step at that UTC second or up to one second
late. Set the clock before starting the procedure.

- The target range is 1 to 2147483647, matching the CSP clock.
- The initial wait and late tolerance must not exceed
  `CONFIG_KFSW_FBO_WAIT_MAX_S` (default 600 seconds).
- UTC is checked every 100 ms. A forward step may make the line due or too late. A
  backward step keeps waiting, never longer than the configured maximum.
- An unset or failed clock aborts the line, also during the wait.
- `fbo stop` ends the wait at once, even with `on-error continue`.
- A pending wait is lost at restart.

The Pico W profile has no secure random source, so remote releases send a single
request without ticketed retries. After a timeout, check the remote state before
resubmitting a command.

### The time-tagged queue

Queued commands can run after the ground link closes. On a test node
with an empty queue, enter both `add` commands within 60 seconds.

```text
fbo sched add +60 0 "noop"
fbo sched add +60 0 "noop"
fbo sched list
fbo sched status
```

The second add returns `index=0 repeated=yes` and the list shows one entry. A
duplicate has the same time, destination and command text as an entry that is
`scheduled` or `running`. Once that entry finishes, the same add schedules another
execution. If a reply is lost, check `fbo sched list` and the target state before
submitting the command again.

| Time | Clock | Behavior |
| --- | --- | --- |
| `+seconds` | Monotonic, from the first accepted add | Wall clock changes have no effect |
| `@1900000000` | Absolute UTC second | Refused with `-ENODATA` while the clock is unset |

The destination follows the time. Use `0` for this node. A node cannot schedule
its own restart or another irreversible local command.

To cancel an entry, use its slot number from `fbo sched list`, for example
`fbo sched cancel 0`. `fbo sched clear` removes every entry that is not running.
The ground can also use `fbo_sched_add`, `fbo_sched_cancel` and `fbo_sched_clear`
over CSP.

Compare `fbo_sched_hash`, the CRC32 of the entry hashes in slot order, to check the
queue contents. Execution status does not change it.

#### Deadline

The deadline is the due time plus `fbo_sched_latency_s` (default 60 seconds).
Saving the entry, waiting for a handler or client, and preparing a ticket all
count. The scheduler makes a final check just before dispatch.

| Final check | Result |
| --- | --- |
| At the deadline | Admitted |
| After the deadline | Marked `overdue` (`-ETIME`). The command is not dispatched |
| UTC lost or stepped back before the due time during admission | Returns to `scheduled`, or becomes `failed` if that change cannot be saved |

Relative entries expire even 1 ms past the limit. Absolute entries use whole
UTC seconds.

Delivery, execution and replies can finish after the deadline. The full reply
timeout applies after dispatch, and expiry stops further retries. Check
`fbo sched list` for the entry status and command result.

**Warning.** `cmd=8` means the reply was lost and the outcome is unknown. Check the
target state before issuing a new command. The scheduler never repeats an
irreversible execution request.

With CSP commands enabled, the service refuses a latency below the command
reply timeout, rounded up to whole seconds.

#### Capacity and persistence

`CONFIG_KFSW_FBO_SCHEDULE_BURST` (default 1) bounds how many entries one pass
releases, so a forward clock step does not release everything at once.

The queue has `CONFIG_KFSW_FBO_SCHEDULE_ENTRIES` slots (8 by default). When it is
full, a new entry replaces the oldest finished one. A queue full of waiting or
running entries refuses with `-ENOSPC`. Cancelling an entry that has already run
returns `-EALREADY`.

With `CONFIG_KFSW_FBO_SCHEDULE_PERSIST` (on by default), absolute entries are saved
in `/kfsw/fbo-schedule.dat`. Relative entries stay in RAM. If saving an add, cancel
or clear of a scheduled absolute entry fails, the queue stays unchanged and the
failure is logged and counted.

An absolute entry with persistence enabled is released in this order.

1. Save the entry as `running`. If that save fails, the entry reports `failed`
   and the command does not run.
2. Record the `released` event (event 4 of the fbo source), so a command that
   never returns still leaves its trace.
3. Make the last deadline check. If it stops the entry, the command did not
   run. An `overdue` event (event 5) follows, or the entry goes back to
   `scheduled` and is released again later.
4. Dispatch the command and save the result. If this last save fails, the file
   can still say `running` even when the command succeeded. Check the target
   before adding the command again.

Relative entries and builds without persistence skip the saves.

At boot this provisional policy applies to each saved entry.

| Saved as | After the reset |
| --- | --- |
| scheduled, relative | `dropped`, reported, never released. Only firmware that still saved relative entries leaves one |
| scheduled, absolute | waits for UTC, then follows the same admission deadline as before the reset |
| running | `failed` with outcome unknown: the command may have taken effect, so it is never released again |
| completed, failed, overdue, cancelled | unchanged, until cleared or replaced by a new entry in a full queue |

A relative entry is gone after a reset, whatever its state, and no event says so.

A damaged, truncated or unknown record is ignored with a warning and the queue
starts empty. Without persistence the queue is RAM only and a reset clears it.
`fbo sched status` shows `dropped` and `save failures`.

| fbo event | Meaning |
| --- | --- |
| 8 | A dropped entry |
| 9 | A release cut by a reset |
| 10 | An ignored record |

Table 34 carries the queue state in `fbo_sched_entries`, `fbo_sched_scheduled`,
`fbo_sched_overdue`, `fbo_sched_clock_set`, `fbo_sched_next_due_s`,
`fbo_sched_next_due_utc`, `fbo_sched_releases`, `fbo_sched_refusals`,
`fbo_sched_overdues` and `fbo_sched_hash`.

## Persistent event journal

```text
journal stats
journal tail 0
journal time 0
journal tail 2 0
```

`CONFIG_KFSW_JOURNAL` keeps important events on the storage volume. The Linux and
Pico W images enable it. Protected evidence is always accepted. Other events must
meet `CONFIG_KFSW_JOURNAL_MIN_SEVERITY` (1, warning, by default).

| Command | Returns |
| --- | --- |
| `journal tail` | Boot identity, source, event ID, severity and the original payload in hex |
| `journal time` | Journal sequence, event uptime in microseconds, UTC and its validity |

Age 0 is the newest committed record. New records shift the ages, so read
`journal time` before and after the tail and check the sequence is unchanged.
Reads consume nothing. The writer samples UTC, and uptime is taken with the event.

### Writer and queue

The writer thread wakes every `CONFIG_KFSW_JOURNAL_FLUSH_MS` (1000 ms by default).
It drains at most `CONFIG_KFSW_JOURNAL_QUEUE_DEPTH + 2 +
CONFIG_KFSW_JOURNAL_EVIDENCE_DEPTH` (22 by default) records per batch.

- A full queue drops incoming events and increments `drop`.
- Boot-ready and retained lastwords reports each have their own slot and are
  queued once per boot.
- Records queued or in progress are in RAM and are lost at power failure.
- A failed write is retried without creating two entries. Later events can fill
  the queue and be dropped meanwhile.

### File and recovery

`/kfsw/journal.bin` takes at most 9664 bytes plus filesystem metadata.

| Part | Default size |
| --- | --- |
| Header | 16 bytes |
| Ordinary records, `CONFIG_KFSW_JOURNAL_CAPACITY` | 128 slots |
| Boot records | 2 slots |
| Fault/recovery records, `CONFIG_KFSW_JOURNAL_EVIDENCE_DEPTH` | 4 slots |
| Total | 134 checksummed 72-byte slots and the header |

At restart the journal skips damaged records and resumes after the largest valid
sequence. Boot identities continue from the retained history and restart at one on
a new volume.

- Incompatible or corrupt headers are kept for retrieval and never reformatted.
- Capacity is in the header, so changing it needs a compatible journal.
- New files use header version 2. Version 1 files with the configured ordinary
  capacity remain readable and grow into the added slots.
- Rotation keeps at least each class's newest quota.
- Downgrading a journal written by this version is unsupported.

If records are missing, run `journal stats`. It reports queue depth, drops, write
errors, damaged slots found at the last recovery, readiness and the last error. It
also runs `journal_admission` and `journal_retention`, which count filtered events,
queue refusals and disk replacements. `drop` is the sum of invalid and capacity
refusals. Counters saturate and the disk replacement counters restart at each boot.

A failed or interrupted write can lose the slot being replaced. Native fault tests
cover these cases. Power-cut testing on hardware is pending.

## Logging<!-- {#logging} -->

Use the log for events and `shell_print` for command replies. Do not use `printk`.
A file names its module once and calls the macro for the level.

```c
#define KFSW_LOG_MODULE KFSW_LOG_MODULE_RADIO
#include <kfsw/services/log.h>

kfsw_log_info("Radio session to node %u established", peer);
kfsw_log_error("Radio protection not started: %d", result);
```

A healthy start logs lines like these.

```text
[INFO] CSP initialized as node 1
[INFO] CSP router started
[INFO] Ground watchdog started, timeout 86400 s, armed
@SERVICES ok failures=0
@READY uptime_ms=0
```

Two kinds of line have their own rules.

- **Markers.** `@SERVICES`, `@BOOT`, `@SOURCE` and `@READY` start the line with no
  level tag. No level hides them.
- **The CSP packet trace.** `csp debug on` logs every packet at INFO under the
  `csp` module. Leave it off on a busy link because it fills the history quickly.

Messages have four levels, DEBUG, INFO, WARNING and ERROR.
`CONFIG_KFSW_LOG_MIN_LEVEL` removes the lower levels from the build. At runtime a
message must pass both the global `log_level` and the per-module `log_levels`.

Each message is one console line. `log_color` turns colour off. The colour codes
wrap the whole line, so `[LEVEL] message` stays intact for scripts.

`CONFIG_KFSW_LOG_SHELL=y` also sends messages and markers to active shell
sessions. It is off by default and in every target.
`config/profiles/log-shell.conf` enables it through `KFSW_EXTRA_CONF_FILE`.
`param set log_shell 0` stops the mirror and `param set log_shell 1` resumes
it. The parameter is a live, non-persistent u8 at table 25 offset `0x0d` and
starts at 1. Messages before the shell is ready and messages from interrupt
context reach only the console.

### Log history

`log history` prints up to 32 records locally, and `log history <before>` the
ones before that sequence. Each line has the sequence, uptime in milliseconds,
module, severity and up to 191 text bytes. `CONFIG_KFSW_LOG_HISTORY` enables the
RAM ring.

| Pool | Capacity |
| --- | --- |
| Ordinary, `CONFIG_KFSW_LOG_HISTORY_DEPTH` | 32 by default, 1 to 128, 96 on the L496 |
| Reset and lastwords | One separate slot each |
| Fault/recovery, `CONFIG_KFSW_LOG_HISTORY_EVIDENCE_DEPTH` | 4 by default |

On the L496, messages from before a reset are still readable after the new start.

Each record is a cbprintf package with a 128-byte payload, and its text is rebuilt
when read. A message too long to package is kept as text, cut at 127 bytes and
marked truncated. Log filters apply first. Zephyr logs, driver output and shell
responses are not captured.

`@BOOT` and the previous run's lastwords text are kept whatever the log level.
Ground watchdog expiry, low-stack alerts, scrub mismatches, limits releases and
table-file rejections use the fault pool. A full pool replaces its own oldest
message.

`log history` and full remote reads take the protected records first, then the
newest ordinary messages, 32 at most. Smaller remote reads take the newest records.
The sequence can contain gaps. A read reports a change if a selected record
disappears.

| Counter | Counts |
| --- | --- |
| `log_history_lost` | Ordinary retention replacements, read-only and saturating |
| `log_evidence_lost` | Protected replacements, read-only and saturating |
| `log_dropped` | Runtime filtering |

`log history` prints both replacement counters. An old header (before version 4),
image mismatch or bad CRC starts an empty history and clears them.

### Debugger text mirror

From the workspace root, build the reference NUCLEO-L496ZG image:

```bash
./k-fsw/tools/build.sh nucleo_l496zg --semihost
./k-fsw/tools/debug.sh nucleo_l496zg
```

`config/profiles/log-semihost.conf` copies each K-FSW console line, markers
included, to the debugger. The UART console is unchanged. Zephyr logs, driver
output and shell replies are excluded. The profile leaves
`CONFIG_LOG_BACKEND_SEMIHOST` and remote dictionary export unchanged.

`--semihost` keeps the normal target directory. Run
`./k-fsw/tools/build.sh nucleo_l496zg` again without the option to remove the
profile. To keep the debug image separate, use `--profile log-semihost`.

```bash
./k-fsw/tools/build.sh nucleo_l496zg --profile log-semihost
KFSW_BUILD_DIR="$PWD/build/nucleo_l496zg+log-semihost" ./k-fsw/tools/debug.sh nucleo_l496zg
```

Use only one form per build. Both accept `nucleo_l496zg`, `nucleo_f746zg`
and `frdm_k64f` and reject other targets before building.

To capture the mirror on a NUCLEO:

1. Start the debugger through the ST-Link and the OpenOCD runner.
2. Before the image runs, enter in GDB:

   ```text
   monitor reset halt
   monitor arm semihosting enable
   monitor arm semihosting_fileio disable
   continue
   ```

3. Read the lines on OpenOCD's own output, and keep the debugger connected
   for the whole session.

If lines are missing, check that step 2 ran before the image. The node sees an
attached probe but cannot tell whether semihosting is enabled. A failed or partial
write is dropped without retry. Lines are also skipped with no debugger attached,
in a handler, with interrupts masked and in unprivileged thread mode. Cortex-M0/M0+,
TrustZone and non-Cortex-M targets are unsupported.

**Do not enable the profile in flight builds.** Each line halts the core for a
host write, and host latency has no bound. The overhead is unmeasured. Native tests
cover the sink policy. Register behaviour and detach timing have not been tested on
hardware.

### Remote log

```text
kfsw-ground# log remote 1 8          # newest 8 messages of node 1
kfsw-ground# log remote 1 32 2       # warnings and errors only
kfsw-ground# journal remote 1 10     # newest 10 journal records
```

`CONFIG_KFSW_LOG_REMOTE` serves the history, and the journal when
`CONFIG_KFSW_JOURNAL` is set, on CSP port 16 with CRC32. The Linux composition
enables it. Other CSP compositions can use `config/profiles/log-remote.conf`.

A read returns 1 to 32 records and removes nothing. A node that does not answer
within `CONFIG_KFSW_LOG_REMOTE_TIMEOUT_MS` (3000 ms) is logged as a warning.

The serving node's `log_remote_format` parameter picks how messages travel.

| Value | Format | On the requesting shell |
| --- | --- | --- |
| 0 | text, formatted on the serving node, at most 190 bytes | the message |
| 1 | dictionary: the package as held plus a four-byte IEEE CRC32 | `pkg=00000000:<hex> crc32=<hex>` |

Text is the compiled default. To start in dictionary mode, add this to an
extra configuration alongside `config/profiles/log-remote.conf`:

```text
CONFIG_KFSW_LOG_REMOTE_DEFAULT_DICTIONARY=y
```

`CONFIG_KFSW_LOG_REMOTE_DEFAULT_TEXT=y` selects text. The choice sets the
initial value and the reset default. A restored persistent value takes
precedence, and a write to `log_remote_format` applies at once.

Dictionary records are smaller on a radio link and carry no text. Decode a
capture on a host with the ELF of the exact image that sent them:

```bash
./k-fsw/tools/ground/log-decode.py --elf build/nucleo_l496zg/zephyr/zephyr.elf capture.txt
```

If a record stays marked `not decoded` and the decoder exits 1, its CRC is missing,
malformed or different. Check that the ELF matches the image. The CRC covers at
most 191 bytes of the rendered text, with CR/LF replaced by spaces and without the
terminating NUL. A different image that renders the same text also passes.

Dictionary mode needs a new requester and decoder. Text mode works in both
directions.

| Dictionary combination | Result |
| --- | --- |
| Old node, new decoder | The package has no CRC and the decoder refuses it |
| New node, old requesting node | The four-byte trailer is rejected as malformed |
| New requesting node, old decoder | The `00000000:` guard makes the decoder fail on a four-byte package |

With `CONFIG_KFSW_LOG_HISTORY_RETAINED` (on by default), earlier messages stay
readable after a reset that preserves RAM and sequence numbers continue. A power
cycle clears the ring. Set the option to `n` for a ring that always starts empty.

A ring from another image starts clean. A damaged or partly written record is
dropped and the others stay.

## Parameters

Parameters are named, typed values grouped in tables. Run `param listall` to see
them, or `param get <name>` for one value. The application passes the enabled tables
to `kfsw_param_init()`, which checks them.

| Callback | When | Can fail |
| --- | --- | --- |
| Validator | Before a write, without changing hardware or owner state | Yes |
| `apply` | Before scalar storage is committed | Yes. Its errno reaches the local caller |
| `changed` | After a successful write | No |

Registry initialization copies defaults without calling `apply`.

```text
KFSW_PARAM              local tables and API
KFSW_PARAM_PERSISTENCE  needs KFSW_PARAM and KFSW_STORAGE
KFSW_PARAM_CSP          needs KFSW_PARAM and KFSW_CSP
KFSW_FTP                needs KFSW_STORAGE and KFSW_CSP
```

`KFSW_PARAM` does not need CSP. `tests/param-local-smoke.sh` builds a
local-only composition.

### Tables

A parameter is addressed by table and offset. Run `param whichtables` to list the
tables and the layer that defines each one.

| Numbers | Used by |
| --- | --- |
| 0 | Reserved, never valid |
| 1-24 | Application, platform and comms |
| 25-49 | Services, one table each |
| 50-99 | Modules |
| 100-255 | Reserved; rejected by the current registry |

On the wire the table is the high byte and the offset the low byte. Offsets
are unique inside a table. Names are unique on the node and up to
`KFSW_PARAM_NAME_MAX` (32) characters. A longer name is refused at
registration. Each name starts with the short name of its table or owner, such
as `board_node_id` or `csp_route_table`.

A renamed parameter keeps its old name in `former_name`, so gets, sets, snapshots and
remote lookups still find it. Listings show only the current name, and the ICD lists
both. A former name may not belong to another parameter.

Read `param_icd_version` to check which interface version the node has. It goes up
once for each change a ground tool has to follow (`KFSW_ICD_VERSION` in
`parameter.h`).

Give each new definition set a one-line `description` of the table.
`param whichtables` prints it in its `holds` column.

| ID | Layer | Name | Source |
| --- | --- | --- | --- |
| 1 | core | `board` | `k-fsw/app/src/parameters/board_table.c` |
| 2 | core | `system` | `k-fsw/app/src/parameters/system_table.c` |
| 3 | core | `telemetry` | `k-fsw/app/src/parameters/telemetry_table.c` |
| 4 | core | `csp` | `k-fsw/app/src/parameters/csp_table.c` |
| 5 | core | `storage` | `k-fsw/app/src/parameters/storage_table.c` |
| 6 | core | `watchdog` | `k-fsw/app/src/parameters/watchdog_table.c` |
| 24 | core | `test` | `k-fsw/tests/support/parameter_definitions.c` |
| 25 | service | `log` | `kfsw-services/src/log.c` |
| 26 | service | `param` | `kfsw-services/src/param-parameters/` |
| 27 | service | `event` | `kfsw-services/src/event-parameters/` |
| 28 | service | `command` | `kfsw-services/src/command-parameters/` |
| 29 | service | `ftp` | `kfsw-services/src/ftp-parameters/` |
| 30 | service | `fwu` | `kfsw-services/src/fwu-parameters/` |
| 31 | service | `health` | `kfsw-services/src/health-parameters/` |
| 32 | service | `boot` | `kfsw-services/src/boot-parameters/` |
| 33 | service | `hk` | `kfsw-services/src/hk-parameters/` |
| 34 | service | `fbo` | `kfsw-services/src/fbo-parameters/` |
| 35 | service | `gndwdt` | `kfsw-services/src/gndwdt-parameters/` |
| 36 | service | `resmon` | `kfsw-services/src/resmon-parameters/` |
| 37 | service | `table` | `kfsw-services/src/table-parameters/` |
| 38 | service | `remexec` | `kfsw-services/src/remexec-parameters/` |
| 39 | service | `scrub` | `kfsw-services/src/scrub-parameters/` |
| 40 | service | `limits` | `kfsw-services/src/limits-parameters/` |
| 50 | module | `radio_uhf` | `kfsw-modules/radio-uhf/parameters/` |
| 51 | module | `temp_example` | `kfsw-modules/temperature-sensor-example/parameters/` |
| 52 | module | `gpredict` | `kfsw-modules/gpredict/parameters/` |
| 67 | module | `button` | `kfsw-modules/gpio-ctrl/parameters/` |
| 68 | module | `gpio` | `kfsw-modules/gpio-ctrl/parameters/` |

A table is registered only when its service or module is enabled. The `fwu`
table is read-only except for the FWU lite timeout and retries.

### Write modes

The `mode` column of `param listall` comes from each definition:

| Mode | Meaning |
| --- | --- |
| `r` | Read-only |
| `rp` | Read-only, saved in the snapshot |
| `w` | Applied now, lost at reset |
| `wp` | Applied now and saved |
| `wb` | Read at the next boot, lost at reset |
| `wpb` | Saved and read at the next boot |
| `l` | Applied live |
| `a` | Remote writes require the node PIN |

A definition with a change callback, or flagged live, applies at once. Writing
a `b` parameter prints that a reboot is needed. The service tables below use
the same letters.

### Strings and arrays

A `KFSW_PARAM_STRING` holds up to `CONFIG_KFSW_PARAM_STRING_MAX` bytes (104 by
default) including the terminator, and a longer write is refused. A
`KFSW_PARAM_DATA` array is always written whole and validated as a whole.
Reads and writes use caller buffers without allocation.

### Sampled values

`sample` refreshes a value before a local or remote read. It runs under the
table lock and must not call the parameter API.

Remote writes use `kfsw_param_read_stored_entry()` to skip sampling.

### Console echo and colour

`echo_enabled` in table 28 is off by default, so a scripted session does not
show each command twice. Turn it on to see what the console received.

### Build-time settings

| Parameter | Limit |
| --- | --- |
| `ftp_root` | Read-only because the path resolver uses a compile-time string |
| `ftp_chunk_size` | Can only be lowered because the transfer buffer is sized at build time |
| `fwu_lite_block_size` | Read-only because its buffer is sized at build time |
| `uhf_link_state` | Reports `unknown` because the radio module does not query the modem |

### Remote parameters<!-- {#remote-parameters} -->

```text
kfsw:~$ param get 2 log_level
kfsw:~$ param set 2 log_level 2
kfsw:~$ param listall 2
```

`CONFIG_KFSW_PARAM_CSP` adds `parameter_csp.c` and the parts of
[libparam](https://github.com/spaceinventor/libparam) it needs. The local
tables are served on CSP port 10 (values) and 12 (descriptors). The client
caches the descriptors of one remote node, up to
`CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE`.

1. A named read asks the node for that one descriptor and then the value.
2. If the node does not answer the lookup, the client downloads its whole
   descriptor list.
3. The list arrives one indexed descriptor at a time and is checked with a
   table CRC. A failed download leaves no partial cache.

| Limit | Value |
| --- | --- |
| No reply within `CONFIG_KFSW_PARAM_TIMEOUT_MS` | Sent again, up to three times for a list entry and twice for a name |
| One table's descriptors, `CONFIG_KFSW_PARAM_LIST_TIMEOUT_MS` | 10000 ms |
| The same limit in `testbench/profiles/nucleo-testbench.conf` | 40000 ms, because a listing takes about 35 s over that bench's 57600 baud radio |

A worker handles value requests. When its queue is full, the server drops the
request and increments `param_requests_dropped`.

**Unsigned requests are accepted by default.** With
`CONFIG_KFSW_CSP_HMAC_REQUIRE=y`, unsigned PUSH requests and unsigned PULL responses
are dropped without a reply and counted in `param_requests_dropped`. Unsigned PULL,
PULL_ALL and descriptor requests still work. Signed writes still need validation, and
the PIN where one applies.

Remote writes are sent once. Remote reads retry only `-ETIMEDOUT`, with at most three
attempts inside the caller's deadline. The default budget is
`CONFIG_KFSW_PARAM_LIST_TIMEOUT_MS + CONFIG_KFSW_PARAM_TIMEOUT_MS`
(10000 + 1000 ms). Values from a retried read may come from different moments.

If remote reads are slow, check `param_read_resends` on the requesting node (table 26,
offset `0x20`, wire ID `0x1a20`). It counts extra request packets since boot and
saturates at `4294967295`.

Each node validates the complete remote write before applying it. A request
containing a fallible scalar must contain exactly one value. A rejected write keeps
the previous value, and a failed application gets no success acknowledgement.

### Defaults, save and load

| Command | RAM | Saved snapshot |
| --- | --- | --- |
| `param set <name> <value>` | Changed | Written for snapshot values with autosave on |
| `param verify [node] <name>` | Compared with saved value | Read only |
| `param save` | Unchanged | Replaced |
| `param persist <table>` | Unchanged | Replaced, with a count for that table |
| `param load` | Updated from valid entries | Unchanged |
| `param defaults` | Snapshot values back to defaults | Unchanged |
| `param clear` | Unchanged | Deleted |

With `param_autosave` on (the default), a request saves the snapshot entries it
changes. Before restarting, run `param verify` and check `param_save_failures`. After
a failed save the accepted value is still live in RAM.

The snapshot commands leave owner-managed storage alone. `param_persistent` counts
those parameters too. See @ref persistence for memory choices and fallback behavior.

## Parameter persistence

The snapshot is `/kfsw/params/parameters.dat`, written through
`/kfsw/params/parameters.tmp`.

| Part | Content |
| --- | --- |
| 20-byte header | Magic `KPAR`, version 1, sizes, entry count and CRC32 |
| Each entry | Name, type, length and big-endian value |
| Limits | 2048 bytes and 64 entries |

In table 26, `param_persist_max_bytes` gives the byte limit.
`param_persist_bytes` gives the size of the most recently saved or loaded
snapshot and keeps its value after `param clear`.

Loading checks size, structure, names and CRC before anything is applied.

- A duplicate name, a name containing a zero byte or two names for the same
  entry invalidate the file before any callbacks run.
- Unknown names and entries with a different type are skipped, so another image
  version keeps the values it understands.
- A bad snapshot is logged, the compiled defaults stay, and startup continues.
  The filesystem is not reformatted.

If a save fails, the previous snapshot stays. The CRC detects corruption and
provides no authentication.

### What may be persistent

| Combination | Registration |
| --- | --- |
| Persistent with `.apply` | Refused with `-EINVAL` naming the parameter |
| Persistent with `.apply` and `KFSW_PARAM_FLAG_OWNER_STORE` | Accepted |
| Read-only and persistent, such as `boot_count` | Accepted. Saved in the snapshot and refused to a writer |

A snapshot is restored as a whole, so one fallible entry could block every other
value.

`KFSW_PARAM_FLAG_OWNER_STORE` marks a value its owner keeps elsewhere, and the restore
skips it. `boot_attempts_left` and `boot_attempts_max` in table 32 use it, with values
held in the platform boot store.

## Parameter tables as files

Change several settings in one operation. The node checks every value
before it applies any of them.

![Upload a table, check it, then load it. A failed check leaves the current values intact.](../media/table-load.svg)

Try table 34 on node 2. File transfer paths start at `/kfsw/ftp`.
The node's shell uses the full path.

| Where | Command |
| --- | --- |
| Node 2 | `table dump 34 /kfsw/ftp/tables/fbo.tbl` |
| Ground | `ftp get 2 /tables/fbo.tbl /fbo.tbl` |
| Ground, after editing | `ftp put 2 /fbo.tbl /tables/fbo.tbl` |
| Node 2 | `table check /kfsw/ftp/tables/fbo.tbl` |
| Node 2, after a successful check | `table load /kfsw/ftp/tables/fbo.tbl` |

The first dump creates the directory. To upload without a prior dump, run
`ftp mkdir 2 /tables` first. Use `table show` to check the result.

The file has a 20-byte header (magic `KTBL`, version 1, payload size, entry
count, the table identifier and a CRC32) and then one entry per value with the
offset within the table, the type code, the length and the big-endian value.
`CONFIG_KFSW_TABLE_MAX_ENTRIES` (16 by default) caps the entries in a file and
sizes the read buffer and the values held for a revert.

Before writing anything, a load checks the header, the CRC and every entry.

- The offset names a parameter in that table and appears only once.
- The type code and length match the parameter.
- The parameter is not read-only.
- The parameter's own range check passes.

The first entry that fails stops the load and is reported by position, offset
and errno. Nothing is applied.

`table revert` undoes the most recent load, once, and only before a reset. Run
`param save` after a load that must survive a reset.

A file containing a fallible scalar must contain only that value. A failed load
returns the application errno and keeps the previous revert state. A failed revert
can be retried. **A revert does not undo any physical effect.**

`table dump <table> <path>` writes the current writable values. It counts separately
the values the format cannot encode and the values that need their own file because
they have an apply callback.

| Dump condition | Result |
| --- | --- |
| Every writable value is skipped, as with the button-test LEDs | `-ENOTSUP`. Any previous file is untouched |
| Missing table, or no writable values | `-ENOENT` |

Check the dump result before fetching the file. A later load can still fail
validation or application.

Table 37 reports the state, the last file, and the load, rejection and revert
counters.

## Storage

Run `storage info` to inspect the [LittleFS](https://github.com/littlefs-project/littlefs)
volume at `/kfsw`. The board chooses its partition through
`kfsw,storage-partition` in devicetree.

| Target | Persistent storage | Scratch space at `/kfsw/tmp` when enabled |
| --- | --- | --- |
| Linux | 256 KiB in `build/linux/kfsw-storage.bin` with the runner | 32 KiB |
| NUCLEO-L496ZG | Last 64 KiB of the 1 MiB flash | 32 KiB |
| Pico W | See @ref targets for the flash layout | 16 KiB |
| FRDM-K64F | Disabled | Disabled |

The RAM disk starts empty on each boot. Services use the Zephyr
[filesystem API](https://docs.zephyrproject.org/4.4.0/services/file_system/index.html).

In the L496 application-only layout, code occupies up to 960 KiB
from offset `0x00000000`. LittleFS starts at `0x000F0000`.
`CONFIG_USE_DT_CODE_PARTITION=y` keeps code inside its assigned partition.
Check the MCUboot profile separately before allocating image slots.

### Mount and format

A fully erased partition is formatted and mounted. Anything else that fails to mount
is reported as an error and left as it is.

### One filesystem, two block layers

LittleFS keeps directory metadata in a pair of erase blocks, so a partition needs more
than two of them. These results were measured on the hosted image.

| Blocks | Result |
| --- | --- |
| Two or three of 256 KiB | Fails on the first directory with `-28` |
| The F746's four 32 KiB sectors | Fails on the second directory |
| 4 KiB blocks | Works |

The STM32F746 has 256 KiB sectors, so it needs the ZMS disk, which presents small
logical sectors to LittleFS. The L496, with 2 KiB pages, uses flash directly. The mount
path and storage API are the same on both boards.

### Optional ZMS block translation

`config/profiles/f746-zms-storage.conf` and
`config/profiles/f746-zms-storage.overlay` opt into the platform ZMS disk.
Use them with the shared `f746-recovery-flash.overlay` map, after
`f746-minimal.conf`. No target enables this backend by default.
The selected partition must contain two erase-aligned physical sectors.
The F746 map reserves `[0x80000, 0x100000)`, two 256 KiB sectors.

The disk exposes 48 sectors of 4096 bytes (192 KiB before LittleFS overhead).
Logical sector N uses ZMS ID N+1. Records carry a data CRC.

- **Required patch.** Run `tools/zephyr-patch.sh` first. It makes ZMS report close-ATE
  write errors before it moves to another physical sector.
- **After a write error**, unmount and reinitialize before using the disk again. A
  multi-sector write is not atomic, so earlier sectors can persist.
- **After a failed sector close** on a board with a separate NVS boot budget, remount
  before another update. The mount is invalidated to protect the page holding the boot
  records.
- **Interrupted writes.** The mount skips partially written blocks. A scan error leaves
  the disk unavailable.
- **Unknown media.** Blank media may be initialized. Unknown nonblank media, unsupported
  valid headers and media with all headers destroyed are refused without writes.
  LittleFS may format only when every logical sector is erased.
- **Zephyr updates.** The media check matches the Zephyr 4.4.3 version 1, 32-bit-ID
  format. Check it again when updating Zephyr.

The profile also enables persistent parameters and FTP in the A image. Keep it
out of the golden image, which never mounts the file region. Check that
`zephyr.signed.bin` fits the 256 KiB A partition.

The native suite is `tests/unit/platform_storage_zms`. Erase stalls, wear,
watchdog margins, UART and CAN behaviour and power-loss behaviour have not been
measured on the F746.


## File transfer

K-FSW FTP is the project's own protocol on CSP port 9, with RDP and CRC32. It is
incompatible with Internet FTP, FTPS, SFTP and TFTP. It supports list, stat, mkdir, rm,
put and get.

Paths are virtual and rooted at `/kfsw/ftp` on each node.

```text
FTP path              Zephyr path
/build/sample.bin     /kfsw/ftp/build/sample.bin
/exchange/result.dat  /kfsw/ftp/exchange/result.dat
```

Paths are up to 96 bytes. Relative paths, empty components, `.` and `..`,
backslashes, control characters and embedded NULs are rejected. The sandbox
confines paths and provides no access control. A listing of `/` also shows these roots
when they exist.

| Path | Volume | Writable |
| --- | --- | --- |
| `/hk` | housekeeping sample files, in flash | no |
| `/boot` | firmware slots, with `CONFIG_KFSW_FWU_FILES` | no |
| `/tmp` | `/kfsw/tmp`, RAM, with `CONFIG_KFSW_STORAGE_TMP` | yes |

Nothing in `/tmp` survives a reset. The `kfsw,tmp-disk` chosen node picks the disk,
which is in SRAM2 on the NUCLEO.

A write to `/hk` or `/boot` returns `-EROFS` (wire status 13). Older clients show
`-EIO`. A failed put or get also records errno 30 in its failure event and increments
the failure counters.

`ftp rm [node] <path>` removes one file or empty directory and frees its
storage. The storage root is never removable.

| `ftp rm` target | Result |
| --- | --- |
| Missing path | `NOT_FOUND` (`-ENOENT`) |
| Directory with entries | `-ENOTEMPTY` locally and remotely. Contents are kept |

A transfer that would leave less than `CONFIG_KFSW_FTP_SPACE_MARGIN_BYTES`
(4096 by default) free on its destination volume is refused with `-ENOSPC`
before the partial file is created. When a transfer starts over, the old
partial counts as free space, because it is deleted first. The firmware upload
path writes the slot and is not checked.

### The local node

`ls`, `stat`, `mkdir` and `rm` addressed to the node's own CSP address run
directly on local storage, without a connection or a route. They need storage
mounted and the service started, otherwise they return `-EACCES`. `put` and
`get` need two nodes and return `-ENOTSUP` for the local address.

### Code layout

```text
ftp_client.c, ftp_server.c   requests and responses
ftp_transfer.c               the send and receive loops
ftp_link.h                   transport interface
ftp_link_csp.c               CSP with RDP and CRC32
ftp_protocol.c               wire codec and path checks
ftp_store.c                  file CRC, temporary files and rename
```

Only `ftp_link_csp.c` includes libcsp. A received frame points into the
transport buffer until `kfsw_ftp_link_release()` is called. RDP handles
ordering and retransmission. FTP checks the offset in each data message.

### Transfers

![The FTP server gives the resume offset, writes a temporary file and returns the verified result.](../media/ftp-put.svg)

A download is the same in the other direction:

![The client sends a GET request. The server returns file details, data and a final result.](../media/ftp-get.svg)

File data is sent in chunks of up to 192 bytes. The receiver checks the total size and
IEEE CRC32 before the rename. An existing file is left alone until then.

### Ranges, pacing and status

| Command | Use |
| --- | --- |
| `ftp get <node> <remote> <local> [gap_ms [offset length]]` | Whole file, or exactly `length` bytes starting at `offset` |
| `ftp put <node> <local> <remote> [gap_ms] [pin]` | Upload with optional pacing |
| `ftp put 2 /build/zephyr.signed.bin /firmware.bin 1234` | Firmware upload, ending with the PIN of the node |

**Ranges.** A range replaces the local destination with those bytes after the
same temporary-file sync, size and IEEE CRC32 checks as a whole download. Its
CRC covers the selected bytes, and DATA offsets start at zero within the range.

- Ranges never resume. An interrupted range leaves a partial without a resume
  note.
- A range outside the file is refused, with no clipping. Zero length is valid
  through EOF.
- Arithmetic overflow and ranges over `CONFIG_KFSW_FTP_MAX_RANGE_BYTES` are
  refused. The **PROVISIONAL** default maximum is **1048576 bytes (1 MiB)**.

**Pacing.** The sender sleeps before every DATA block, including the first.
Zero adds no delay. The **PROVISIONAL** maximum gap is **250 ms**, configured by
`CONFIG_KFSW_FTP_MAX_GAP_MS` (build-time range 0..500 ms). At the standard 192-byte
block size, 250 ms limits file payload to at most 768 bytes/s. Retransmission traffic
is additional. Pacing applies per transfer, in both directions.

**Firmware PIN.** A last argument of four characters is always the PIN. It is
checked before the slot is opened and again before activation. An upload of any
other file is refused if it carries one.

**Status.** `ftp status [node] <client|server>` reads the latest transfer on
that side. It shows request ID, active/idle, bytes done/total, average bytes/s
and last negative errno.

- The values stay until the next transfer or reboot. All fields are zero before the
  first transfer.
- Active includes final verification and commit.
- Resumed bytes count toward progress. The rate counts only bytes moved during the
  current attempt, averaged over its elapsed time, and freezes at completion.
- Status can be queried during a transfer. Other overlapping operations receive busy.

The C API provides `kfsw_ftp_get_ex()` / `kfsw_ftp_put_ex()` with
`struct kfsw_ftp_options`, plus `kfsw_ftp_status_local()` and
`kfsw_ftp_status_query()`. NULL options send the original wire requests. Explicit
options use the extended opcodes even when all values are zero.

#### Wire extensions

The version is 1 with a 24-byte big-endian header. These opcodes extend the original
1..17.

| Number | Meaning |
| --- | --- |
| 18 | Extended GET request |
| 19 | Extended PUT request |
| 20 | Transfer status request |
| 21 | Transfer status response |

Extended GET/PUT carry 12 data bytes. A firmware upload is an extended PUT with
16.

| Payload offset | Field |
| --- | --- |
| 0 | BE32 gap in ms |
| 4 | BE32 source offset |
| 8 | BE32 range length |
| 12 | PIN as four ASCII digits, firmware upload only |

- Flag bit 0 retains resume. New bit 1 selects a GET range. Range and resume
  cannot be combined.
- Without range, source offset and length must both be zero. Range header
  offset, size and CRC must be zero.
- Replies and DATA retain opcodes 9..15. Range GET_INFO carries range length,
  range CRC and zero offset.

| PUT to the firmware path | Status |
| --- | --- |
| Without the PIN | 15 (denied) |
| Longer request to a node from v1.2.5 or earlier | 1 (invalid request) |
| Node without opcode 19 | 9 (unsupported) |

Status requests have no path/data and all header payload fields zero. Flags
select 0=client or 1=server. Responses echo the query request ID, set flag bit 0
while active, and put bytes done, total and rate B/s in the header offset,
total_size and crc32 fields respectively. The eight-byte data payload holds
BE32 transfer request ID followed by the last signed errno encoded as BE32
two's complement. The header status is the query result. Malformed queries receive
INVALID_REQUEST.

Old and new nodes interoperate when no options are requested. An old server replies
GET_RESULT/UNSUPPORTED with request ID zero to opcodes above 17. The client then returns
`-ENOTSUP` and never falls back, so a range or pacing request is never silently ignored.
Compatibility tests use a scripted transport without live CSP routers.

### Resuming a transfer

Ask for the same file again to continue an interrupted transfer, in either
direction.

The receiving node keeps `<path>.part` next to the destination file.
`<path>.part.map` records a magic, a version, the intended size and CRC32, and a CRC32
over those fields.

| Direction | Check before resuming |
| --- | --- |
| Upload | The PUT request carries size and CRC32. The server continues only when its note matches them |
| Download | The GET request carries the note's size and CRC32 and the bytes already on disk. The sending node compares them with the file it holds now |

After a download mismatch the client discards its partial and starts again.

The transfer resumes from the partial's own size, and the final check still covers the
whole file. A request without the resume flag discards the partial. An abandoned partial
stays on disk until that path is transferred or deleted.

The server handles one transfer and answers `busy` to a second connection. Each receive
waits up to `ftp_timeout_ms` (15 s by default). `ftp generate` is limited to 32768
bytes.

## Command service

The shell looks up a command by name. A CSP client sends the numeric ID.
Both reach the same handler on the destination node.

![The shell resolves status 2 to info. The command service on node 2 accepts command ID 2 on port 11.](../media/command-dispatch.svg)

`CONFIG_KFSW_COMMAND` enables the registry. Each entry has a name, an ID,
up to four typed arguments and a result.

Operators reach each command from its shell group, `status`, `event`, `journal`, `hk`,
`fbo sched`, `golden`, `reboot`, `csp reboot` or `gndwdt`. A new operator command needs a
place in a group.

Startup refuses the registry for duplicate IDs or names, missing handlers, unsupported
argument types or too many arguments. A failed initialization can be retried. A concurrent
one receives `-EBUSY` and a later one `-EALREADY`.

Remote requests run on the command server thread. Local calls run on the calling
thread.

- An invocation waits up to `CONFIG_KFSW_COMMAND_ADMISSION_MS` (500 ms by
  default) for the mutex, then returns `busy` without running its handler.
- The detail names the command in flight when the wait expires. That command
  may already have finished by the time the caller reads the reply.
- Handler execution time is not limited. The CSP server serves one request at a
  time, so a running remote handler can delay accepting later requests.

**If a command is stuck**, send `reboot`, `golden_enter` or `fbo_stop` with the PIN. They
run beside a handler stuck in the shell, a procedure or a scheduled release. A handler
stuck on a remote request blocks every remote command, including `reboot`. Health then
resets the node, see @ref health_command_server. A file being saved keeps its old content.

An exclusive procedure refuses every command from elsewhere, except one with the
right PIN. That one runs and counts as interleaved.

An FBO line refused as `busy` reports a failure. A ticket stays usable if it was refused
before the handler ran. After that, a repeated EXECUTE returns the cached result.

A version 1 message has a 12-byte big-endian header with version, opcode,
status, argument count, command ID, request ID and payload size.
Type-length-value arguments follow, and a message always fits one CSP packet.

`CONFIG_KFSW_CSP_HMAC_REQUIRE` applies independently of the PIN, on the command socket
and for [PARAM](#remote-parameters) values. GCM radio protection does not set the command
authentication flag.

### Authority for irreversible commands<!-- {#authority-for-irreversible-commands} -->

A protected action needs the PIN of the target node, `CONFIG_KFSW_NODE_PIN`, in every
request. Any node on any link may send it.

| Protected action | Where the PIN goes |
| --- | --- |
| `reboot`, `golden_enter`, `clock_set`, `routes_keep`, `limits_load`, `fbo_stop`, `storage_format`, `param_clear` | First argument of the command |
| Remote write of a parameter with mode letter `a` | After the libparam queue |
| Upload to `/firmware.bin` over FTP | After the options of the extended PUT |
| FWU-lite activation and Golden replacement | Payload of the request |

- The PIN has four digits, `1234` by default for testing, and is fixed in the
  build, which refuses `0000`.
- A request with no PIN, a short one or a wrong one is refused.
- Local procedures and limits actions are refused even with the right PIN.
- `KFSW_GOLDEN_UPDATE=n` locks Golden whatever the PIN.

**Warning.** The PIN prevents mistakes. It does not stop an attacker on the
link. It travels in clear and has 10000 values. Wrong tries are counted but not
slowed down.

Definitions with `KFSW_COMMAND_FLAG_IRREVERSIBLE` also need
`KFSW_COMMAND_FLAG_PIN`, and the registry refuses one without it. Their
`authority` field names the kind of action in the refusal record.

A person at the debug shell of the node needs the PIN only to reboot it or enter
Golden. Shell FWU finish, table load and revert, `csp clock set` and local
parameter writes take none. Procedures and capture shells cannot run the first
three. Uploading a table file over FTP does not adopt it. The libcsp reboot
service is not bound by this composition.

The shell replaces a typed PIN with stars in its history. The PIN is still
visible on the terminal while it is typed, and in anything that records it.

#### Protected parameter writes

The protected parameters are `boot_confirmed`, `boot_attempts_left`,
`boot_attempts_max`, `gndwdt_enabled`, `ground_wtd_timeout`, `limits_enabled` and
`limits_interval_ms`. The write is a normal libparam PUSH with flag `0x10` in
its second byte and the PIN as four ASCII digits at the end of the packet, after
the hardware ID if there is one. Writes of other parameters, and all reads, keep
the libparam format.

| Sender | Target | Protected write |
| --- | --- | --- |
| Sends the PIN | Checks the PIN | Applied if it is right, else answered `denied` |
| Sends no PIN | Checks the PIN | Answered `denied` |
| Sends the PIN | v1.2.5 or earlier | Nothing applied: `denied`, or no answer from a node that trusts the sender |
| Sends no PIN | v1.2.5 or earlier | Decided by the node list of the target |

#### Clock writes

| Command | Sends |
| --- | --- |
| `csp clock <node> sync <pin>` | The time as the command `clock_set` |
| `csp clock <node> sync` | The CMP request, for nodes that are not K-FSW or are older |

A standard CMP clock request cannot carry a PIN, so a write is dropped without an
answer, counted and logged. Reads stay open.

**Warning.** The schedule and `limits.txt` keep the whole command line, so anyone who can
read those files can read a PIN written there. The log leaves the arguments out.

#### Refusal records and counters

Every authority refusal increments `cmd_auth_refused` (`28:0x1c`), emits command event 4
when events are enabled, and logs a warning with class, command ID, node and ingress. The
counter includes non-registry checks and ticket PREPARE refusals.

| Event 4 byte | Content |
| --- | --- |
| 0 | Command ID and node as big-endian u16 |
| 4 | DENIED |
| 5 | Class, 0 other, 1 reboot, 2 activation, 3 table. Clock writes are other |
| 6 | Provenance flags, bit 0 CSP, bit 1 HMAC, bit 2 shell |
| 7 | Nine bytes of the ingress name, truncated or zero padded |

Non-registry operations use command ID zero.

**Warning.** Legacy requests are not deduplicated. After a lost reply, check the node
state before sending a command again.

Table 28 counts dispatch outcomes by final status since boot. A call refused before
dispatch is not counted.

| Parameter | Description in the table |
| --- | --- |
| `cmd_invoked` | Recorded dispatch outcomes since boot; wraps at 2^32 |
| `cmd_failed` | Other than OK, ACCEPTED, UNKNOWN, DENIED; wraps at 2^32 |
| `cmd_unknown` | UNKNOWN outcomes since boot; wraps at 2^32 |
| `cmd_rejected` | DENIED outcomes since boot; wraps at 2^32 |
| `cmd_registered` | Commands in the frozen registry |
| `cmd_timeout_ms` | Timeout for new remote invocations |
| `cmd_auth_refused` | Protected actions refused since boot; wraps at 2^32 |

### Ticketed retries

`CONFIG_KFSW_COMMAND_RETRY` lets a remote request end in `--retry`, for example
`csp reboot 2 1234 --retry`. It is enabled in the Linux image. Both peers must
support it and have working entropy.

1. The invocation reserves a ticket. Up to three PREPARE attempts reuse the same
   request bytes.
2. It executes the ticket. Irreversible EXECUTE is sent once. Other EXECUTE
   requests may use up to three attempts.

The call fails if the peer does not support tickets. Typing the command again starts a new
operation.

**Warning.** Never automatically retry an unknown irreversible outcome. First check the boot
count, reset cause, running image, FWU state and device feedback.

| Outcome | Meaning and operator action |
| --- | --- |
| `accepted` (7) | Reboot or golden restart was scheduled. This does not prove a new boot completed. |
| completed (`OK`, 0) | The synchronous handler completed its reported effect. FWU READY proves activation preparation, not that the image has booted. |
| `failed` (5) | The handler reported failure; inspect its detail and target state. A refusal is `denied` (3). |
| `outcome-unknown` (8) | Execution was interrupted, the ticket expired/was lost, or an irreversible reply was lost. Reconcile; do not retry automatically. |

The node keeps `CONFIG_KFSW_COMMAND_RETRY_SLOTS` tickets (8) for
`CONFIG_KFSW_COMMAND_RETRY_WINDOW_MS` (60000) by default. A new call gets BUSY
when all are in use. EXECUTE with an expired or unknown ticket returns
`outcome-unknown` and never runs the handler. A restart discards every ticket, so
exactly-once execution does not hold across a reset.

The shell prints the request ID and ticket for irreversible operations. An unknown
transport outcome includes them in its detail.

FWU-lite uses its own request ID, transfer ID and generation.

| Firmware case | Result |
| --- | --- |
| Stale or missing activation generation | Wire status 11 (`outcome-unknown`). The client reports `-EINPROGRESS` |
| Lost activation reply | `-EINPROGRESS`, with no activation resend |
| Successful activation response | Preparation was accepted. Check image and boot feedback for completion |
| Standard FTP firmware PUT loses its final receipt | `-EINPROGRESS` |
| FTP wire status 15 | The PIN is missing or wrong |

The FWU-lite warning log carries the request, transfer and generation. Uploading
the same image again is a new operation and does not reconcile the first.

#### Wire format

Version 2 adds an eight-byte token to the header (20 bytes total), preserving
argument encoding.

| Opcode | Use | Token |
| --- | --- | --- |
| 3 | Prepare | Random client nonce |
| 4 | Returns a ticket | Random server ticket |
| 5 | Executes the ticket | The returned server ticket |
| 2 | Returns the result | Server ticket echoed |

The cache matches source node, ticket, command ID, request ID, argument count
and the entire payload. A repeated prepare returns the same ticket without extending its
deadline. A repeated execute returns the recorded result. A failed entropy read prevents
allocation. Clock changes do not affect ticket lifetimes.

## Remote shell execution

`CONFIG_KFSW_REMEXEC` lets an operator list the shell commands a node offers
and run one on CSP port 8, with its output returned to the requesting node. The
Linux, NUCLEO L496 and Pico W images enable it. Capturing output needs a second
shell instance, one more thread of `CONFIG_SHELL_STACK_SIZE`, measured on the
L496 at 6924 bytes of flash and 8832 of RAM.

Only commands the composition marks can run. There is no wildcard, no debug mode and no
PIN.

### How a composition marks a command

The list lives with the composition in
`k-fsw/app/src/remexec/remexec_allowlist.c`:

```c
static const struct kfsw_remexec_entry remexec_entries[] = {
	{.command = "storage info", .help = "Filesystem totals and mount state"},
};
```

`command` is the shell command with its subcommand and without arguments. `help` is the
line the listing shows.

**Warning.** Marking a command allows all its arguments. Mark only commands whose every
argument is safe to run from the ground, that finish promptly and print little.

`kfsw_remexec_init()` refuses the whole list for any of these errors, and the
node then offers nothing.

- More entries than `CONFIG_KFSW_REMEXEC_MAX_ENTRIES` (16)
- An entry without a command or help text
- A command longer than 64 bytes or holding a byte that is not printable
- A repeated command

### What an operator sees

A refusal names the command:

```text
remexec: 'storage test' is not offered for remote execution
```

The saved refusal includes only the first word. An argument could be a PIN.
A refusal leaves `remexec_last_command` unchanged.

A command line is at most 64 bytes of printable ASCII. The server handles one request at a
time, so a second one waits and can time out at the client.

### The output cap and what truncation looks like

```text
node: 2
command: version
output: 200 of 264 bytes, truncated, 64 dropped
K-FSW: v1.1.0
...
```

A reply carries at most `CONFIG_KFSW_REMEXEC_OUTPUT_MAX` bytes, 200 by default, and
reports the rest as dropped. A command that succeeds and overruns the cap reports
`status: ok` with `truncated`. If a long allowlist comes back truncated, use
`remexec <node> get <command>` to narrow it.

### Execution and timeout

```text
node: 18
command: kernel sleep 1500
output: 0 bytes
remexec: ran past its time budget and returned 0
```

A shell handler runs to completion and cannot be aborted. The serving node measures it
against `CONFIG_KFSW_REMEXEC_TIMEOUT_MS` (5000). A client waits one second longer, so a
small overrun is still reported with its output and return value.

| Condition | Result |
| --- | --- |
| The handler outlasts the client wait | The node seems not to answer |
| The handler never returns | It holds the server thread. No later request is served and each client times out. Only the allowlist guards against that |
| The requesting node goes away mid-execution | The command runs to completion. The link discards the reply, nothing is queued or retried, and the serving node's counters record the execution |
| The client timed out | It does not know whether the command ran. Read table 38 or the log on the next pass |
| The request is addressed to the local node | Refused. The capture shell cannot be driven from the shell that asked |

Table 38, all read-only:

| Parameter | Meaning |
| --- | --- |
| `remexec_accepted` | Requests whose command was allowed and run |
| `remexec_refused` | Requests refused before any command ran |
| `remexec_truncated` | Replies that could not carry all the output |
| `remexec_offered` | Commands marked for remote execution |
| `remexec_refusal` | Why the most recent request was refused |
| `remexec_running` | Whether a command is running on this node now |
| `remexec_last_result` | What the last command returned; zero before any ran |
| `remexec_last_ms` | How long the last command took |
| `remexec_last_command` | The last command accepted for execution, including arguments |

See @ref kfsw_services_remexec.

## Resource monitor

| Command | Effect |
| --- | --- |
| `resmon show` | Prints the summary |
| `resmon sample` | Runs a new sweep |
| `resmon alert <percent>` | Sets the threshold |
| `resmon threads` | Lists individual threads |

The resource monitor reads the kernel's thread list every
`CONFIG_KFSW_RESMON_PERIOD_MS` (10000 ms by default) and records stack use.
Threads need no registration. Check both the percentage used and the bytes
left, under the workload the node will run.

Table 36 exposes the measurements:

| Parameter | Access | Meaning |
| --- | --- | --- |
| `stack_worst_used` | r | Highest stack use on any thread since start |
| `stack_last_used` | r | Highest stack use in the most recent sweep |
| `stack_alert_used` | w | A thread at or above this raises an event; `CONFIG_KFSW_RESMON_ALERT_PERCENT`, 90 |
| `stack_worst_free` | r | Unused bytes on the busiest thread |
| `stack_worst_size` | r | Stack size of that thread |
| `stack_sweeps` | r | Sweeps completed |
| `stack_alerts` | r | Times a sweep found another thread at the alert level |
| `stack_threads` | r | Threads the last sweep could read |
| `stack_running` | r | Whether the periodic sweep is running |
| `stack_worst_thread` | r | Thread holding the highest stack use |

A sweep raises one event when a thread reaches the alert threshold. If several do, the
busiest comes first and each later sweep reports one more. The log line also gives the
number of threads over the threshold.

### Inspect individual threads

Run `resmon threads` in the local debug shell. Follow the printed command
(`resmon threads 4`, for example) for the next four rows. Offsets can shift when
threads start or exit.

| Field | How to read it |
| --- | --- |
| Name, `prio`, `state` | Thread name, current Zephyr priority and scheduler state. Smaller priority numbers run first. A pending thread may simply be waiting for work. |
| `free_B` | Unused stack bytes at the high-water mark / stack size. `n/a` means the stack could not be checked or its size fell outside `CONFIG_KFSW_RESMON_MIN_STACK_BYTES` through 4096 bytes. |
| `cycles` | Cumulative execution cycles when Zephyr collects them. Compare the same named thread across two readings under load. `n/a` means no counter is available. |

The L496 profile reports stack margins and leaves cycle counting off.
On native_sim the threads use host stacks, so the list shows `free_B=host`.
The simulator's cycle counts cannot establish MCU execution times.
The command requires one CPU without MetaIRQ priorities and is unavailable
through remote execution.

`KFSW_RESMON` selects `INIT_STACKS`, `THREAD_STACK_INFO`, `THREAD_MONITOR` and
`THREAD_NAME`. Leave the service out where the target cannot afford them.

## Image scrub

| Command | Effect |
| --- | --- |
| `scrub status` | Shows the regions |
| `scrub sweep [region]` | Sweeps now |
| `scrub learn <region>` | Sweeps the region, takes what is on flash now as the reference, then writes the parameter snapshot |

`KFSW_SCRUB` re-reads the image slots and the recovery image and compares a
CRC32 against a saved reference. It finds a bit flip before the image is needed.

| Region | Where | Image starts at |
| --- | --- | --- |
| `slot0` | `slot0_partition` | the partition start |
| `slot1` | `slot1_partition` | the partition start for the previous image a swap left there, else `kfsw_fwu_slot_write_offset()`, one sector in, for an uploaded one |
| `golden` | the `kfsw,golden-partition` node | the partition start |

A region is swept only when it has the bootloader's magic at its image offset, for the
length in the image header. An empty secondary slot reads as `empty` and raises no
fault.

| Parameter | Access | Meaning |
| --- | --- | --- |
| `<region>_reference` | wpb | The learned CRC32; 0 means none is |
| `<region>_measured` | r | What the last sweep read |
| `<region>_bytes` | r | Image bytes swept |
| `<region>_state` | r | 0 empty, 1 unknown, 2 ok, 3 mismatch, 4 unreadable |
| `scrub_sweeps` | r | Sweeps completed |
| `scrub_mismatches` | r | Regions found changed, once per crossing |
| `scrub_last_ms` | r | Monotonic ms at the end of the last sweep |
| `scrub_regions` | r | Regions this build can sweep |
| `scrub_running` | r | Whether the periodic sweep is running |

The reference is learned only on command. A region without one reports `unknown`.

A mismatch logs an error and raises an event once per crossing. So does a region
with a reference that now reads as empty or cannot be read. It re-arms when a sweep
finds the region matching again.

**After an update**, every boot reports a mismatch until the new image is learned. Once
the image is confirmed, run `scrub learn slot0` and `scrub learn slot1` for the slots
that had a reference.

`KFSW_SCRUB` depends on `KFSW_FWU`. `KFSW_SCRUB_PERIOD_MS` defaults to 3600000 ms. The
recovery composition leaves scrub off because it has no parameter persistence.

## Limits

```text
# parameter          cmp  bound  dwell  node  action
stack_worst_used     >    90     3      0     event_stats
```

`KFSW_LIMITS` releases a command when a local or remote numeric parameter crosses a
bound. It depends on `KFSW_PARAM` and `KFSW_FBO`. The rules are in
`limits/limits.txt` under the FTP root, read at boot or with `limits load`.

| Command | Effect |
| --- | --- |
| `limits status` | Shows the service state and any refused line |
| `limits list` | Lists the rules |
| `limits load [file]` | Loads a file on this node |
| `limits load <node> <pin> <file>` | Loads a file on another node |
| `limits sweep` | Sweeps now |

### Rule format

| Field | Rule |
| --- | --- |
| Parameter | Name with an optional `<node>:` prefix, for example `12:t_x > 5 1 0 noop` |
| Comparison | `>`, `>=`, `<`, `<=`, `==`, `!=`. `==` and `!=` are refused on a float |
| Bound | Read as the parameter's own type. A fractional bound on an integer parameter is refused |
| Dwell | Consecutive sweeps that must satisfy the comparison, 1 to 255 |
| Node | Where to release the action |
| Action | Everything after the first five whitespace separated fields, kept as written |

The action must be a command from the command registry, such as `event_stats` or
`noop`, with the right arguments. Shell commands are not actions. A rule may not
restart its own node. The action is checked when the file loads. A line starting
with `#` is a comment. There are no trailing comments.

The prefix selects where to read. `0:` and this node's own address read locally.
It must be an unsigned unicast CSP address. An empty prefix or name, a second
colon and a broadcast address are refused. A nonzero prefix needs
`KFSW_PARAM_CSP`. Remote rules load without contacting the peer and bind their
type on a successful read. A float-only bound with `==` or `!=` is refused at
load.

A file with any bad line is refused whole. The previous rules stay in force,
`limits_parse_errors` rises, and `limits status` and `limits_error_line` name
the line and what was wrong with it.

### Changing rules in flight

A file can remove every rule, so a remote load needs the PIN of that node:

```text
ftp put 2 /limits/night.txt /limits/night.txt
limits load 2 1234 night.txt
```

The shell sends the command `limits_load <pin> <file>`. The reply is `rules: N`, or
`line N:` and what was wrong. Without the right PIN nothing is loaded. Procedures
and rules cannot load a file on their own node, even with the PIN.

If the command times out, read `limits_rules` and `limits_error_line` to see what
happened. The load can wait 5 seconds for a sweep with remote rules. A reset loads
`CONFIG_KFSW_LIMITS_FILE` again, so upload under that name to keep the new rules.

### Firing and sweeping

A rule fires once per crossing.

1. The scheduler of file based operations releases the action one second out. The
   release is recorded and may address another node.
2. The rule latches, and re-arms on the first sweep that finds the comparison
   false.
3. A release that fails is counted in `limits_failures` and tried again on the
   next sweep.

A rule waits at least `CONFIG_KFSW_LIMITS_REPEAT_S` (60 seconds by default)
between two releases. A crossing that outlasts the wait is released when the wait
ends. A shorter one releases nothing, and `limits list` shows the rule as `armed` meanwhile.
Loading a file ends every wait.

Rules are swept every `CONFIG_KFSW_LIMITS_INTERVAL_MS` (10000 ms by default).
Remote reads run on a dedicated workqueue, `CONFIG_KFSW_LIMITS_STACK_SIZE`
(2560 bytes) at `CONFIG_KFSW_LIMITS_PRIORITY` (4), below the router and
servers.

| Remote I/O | Budget |
| --- | --- |
| Periodic sweep | Half the interval, capped at 5000 ms |
| Manual sweep with interval zero | 5000 ms |
| Each node group, up to 16 names per call | Time left divided by the remaining groups, 10 ms minimum |

When less than 10 ms remains, the sweep logs a warning and the next one resumes at the
first unread rule. Deferred rules keep their streak and latch.

A misspelt remote name is not refused at load. Only the rule with that name goes unread,
so check `limits_remote_failures` after loading.

| Failure | Effect |
| --- | --- |
| Remote read fails | Each affected streak resets, the latch stays and nothing is released. Both failure counters rise once per affected rule |
| Returned non-numeric type, float equality, or a bound that does not fit | The streak resets and only `limits_failures` rises. The rule never compares |

`limits_failed_by` names the last node whose read failed and clears when that
node next answers or a file loads successfully. Local rules run first, so a rule
watching `limits_failed_by` sees a remote failure on the next sweep.

| Parameter | Mode | Meaning |
| --- | --- | --- |
| `limits_rules` | r | Rules in force |
| `limits_running` | r | Whether the periodic sweep is scheduled |
| `limits_enabled` | wpla | 0 stops the sweeps and keeps the loaded rules |
| `limits_interval_ms` | wpla | Between sweeps; 0 for none, otherwise 100 to 3600000 |
| `limits_sweeps` | r | Sweeps completed while enabled |
| `limits_fires` | r | Actions released |
| `limits_failures` | r | Parameter reads and releases that failed |
| `limits_remote_failures` | r | Remote reads that failed, counted per rule |
| `limits_failed_by` | r | Last node whose read failed; 0 on recovery or load |
| `limits_parse_errors` | r | Files refused for a bad line |
| `limits_last_fired_ms` | r | Uptime of the last release; 0 before any |
| `limits_last_fired` | r | Index of the rule that fired last; 255 before any |
| `limits_error_line` | r | Line that got the last file refused |

## Watchdogs

Each watchdog resets the node when its check fails. @ref fault_recovery shows
how they fit with the other fault mechanisms.

| Watchdog | Proves | Fed by | Timeout | Enabled in |
| --- | --- | --- | --- | --- |
| Hardware | the CPU still runs | health, while every watched component reports | 8000 ms on the NUCLEO | `CONFIG_KFSW_WATCHDOG`, NUCLEO and Pico W |
| Health | the threads and the system workqueue still run | the main loop (`app`), the CSP router probe (`csp`) and the internal `sys_workq` heartbeat | 4000 ms `app`, 8000 ms `csp`, 3000 ms `sys_workq` (provisional) | `CONFIG_KFSW_HEALTH`, NUCLEO L496 and Pico W, including NUCLEO Golden; F746 Golden stays off |
| Ground | somebody still talks to the node | a ground watchdog feed over CSP | 24 h, from 2 h to 5 days | `CONFIG_KFSW_GNDWDT`, Linux, NUCLEO and Pico W |

### Hardware watchdog

The MCU's independent watchdog, IWDG on the STM32L4, cannot be stopped once started.
`main()` arms it before storage and the services, so a later hang in startup still ends
in a reset. A keep-alive on the system workqueue feeds it until health takes over.

| Startup supervision | Handover |
| --- | --- |
| On | Immediately after arming. `kfsw_platform_watchdog_release()` does not wait. Once it returns, the keep-alive does not feed again |
| Off | When `kfsw_health_start()` runs |

native_sim has no hardware watchdog. The
[NUCLEO target](../targets/index.md#watchdog) explains why it is the independent
watchdog and not `watchdog0`.

### Health

Health feeds the hardware watchdog while every watched component reports in
time. Run `health status` to check it. Health needs the hardware watchdog, so it is off
on Linux. @ref health-guide covers registration, slots, startup supervision, priorities
and reacting before the reset. The supervisor runs in its own thread
at `CONFIG_KFSW_HEALTH_SUPERVISOR_PRIORITY` (default 1). The CSP command
server registers as `command` with a default deadline of 180 seconds.

| Condition | Result |
| --- | --- |
| Runtime miss | Recovers if the component reports again before the watchdog expires |
| Startup budget overrun, failed or unacknowledged takeover, or missing watchdog | Latched. The watchdog is starved for good |
| Refused feed | Returned by `kfsw_health_evaluate()`. `feeding` goes to no and the feed counter does not increase |

**Before flight**, measure startup with `CONFIG_KFSW_HEALTH_TIMING`, `health timing` and
`tools/startup-supervision-timing.py`. Stage budgets, the queue period and deadline, the
takeover limit and the priority order are provisional defaults. MCU flash latency and
physical watchdog bounds need HIL.

| Event | Maximum time |
| --- | --- |
| Queue diagnosis | Dq + P + J |
| Queue reset | Dq + P + J + Tmax |
| Stage diagnosis | Budget + P + J |

@ref health-guide defines the symbols. Table 31 publishes the service and one slot per
named component.

### Ground watchdog

The ground watchdog resets the node when its countdown expires. From another
node's console, feed node 2 and read it back:

```text
kfsw-ground# gndwdt feed 2
node: 2
fed: yes
ground_wtd_cnt: 86400
ground_wtd_timeout: 86400

kfsw-ground# gndwdt show 2
node: 2
ground_wtd_cnt: 86390
ground_wtd_timeout: 86400
```

Only a CSP feed resets the countdown. Any peer can send command 16
(`ground_wtd`) with the exact text `KFSWWSFK`. Pings, telemetry, parameter
traffic and local feed attempts do not count. `gndwdt feed` rejects the local
node's address. To read the countdown without feeding, send `ground_wtd` with
`get`. Both nodes need `CONFIG_KFSW_GNDWDT` and `CONFIG_KFSW_COMMAND_CSP`. The
default port is 11.

The timeout defaults to 24 hours (86,400 seconds). The allowed range is
2 hours to 5 days (7,200 to 432,000 seconds). With `CONFIG_KFSW_LASTWORDS`
enabled, the next boot reports `last_reason` as 6 and the timeout in
`last_detail`.

The feed word prevents accidental feeds and provides no sender authentication. A
duplicate ticketed request leaves the countdown unchanged.

#### Ground contact during procedures

Read `ground_wtd_cnt` before starting an exclusive procedure.

| Procedure | Valid remote feed |
| --- | --- |
| Exclusive | Returns `busy` and leaves the countdown unchanged, also while the procedure waits |
| Shared | Accepted |

If a feed returns `busy`, run `fbo stop <node> <pin>`, then feed again and check the
countdown. After expiry the feed returns `unavailable`. A procedure cannot renew its own
countdown.

Budget for every wait and command plus the next ground contact. Twelve waits of 600
seconds use the entire minimum two-hour window.

#### Ground station and parameters

A ground station built with `tools/k-ground` carries the service to feed other
nodes. Its own countdown starts disarmed because nobody feeds the ground.
`gndwdt on` arms it.

Table 35 exposes:

| Parameter | Mode | Meaning |
| --- | --- | --- |
| `gndwdt_enabled` | wla | Whether the countdown is armed |
| `ground_wtd_timeout` | wla | Timeout in seconds, 7200 to 432000; default 86400 |
| `ground_wtd_cnt` | r | Seconds remaining; zero when stopped, expired or waiting to reset |
| `gndwdt_since_s` | r | Seconds since startup or the last valid feed |
| `gndwdt_contacts` | r | Valid feed commands accepted |
| `gndwdt_expiries` | r | Times the timeout passed |
| `gndwdt_last_node` | r | Sender of the last valid feed |
| `gndwdt_running` | r | Whether the service was started |

Set the timeout with `param set ground_wtd_timeout 86400` locally or
`param set 2 ground_wtd_timeout 86400 <pin>` remotely. The timeout keeps wire ID
`35:0x04`. The older name `gndwdt_timeout_s` is not accepted. The countdown uses
`35:0x18`.

`gndwdt show`, `gndwdt on`, `gndwdt off` and `gndwdt timeout <seconds>` act on
the local countdown.

**Warning.** Changing the timeout or re-enabling the watchdog does not restart the
countdown. A node re-enabled after its deadline can reset at the next check, so send a
valid feed first. A reset already queued is not cancelled.

## Event record

```text
console  FTP put 2 /build/test.txt -> /uplink/test.txt: PASS
         bytes: 256
         crc32: 0ce9d363
event    source=ftp id=1 payload={node:2, bytes:256, crc32:0x0ce9d363}
```

Read another node's events with `event stats <node>` and `event tail <node> <age>`.
Sequence gaps show missing events. `CONFIG_KFSW_EVENT` keeps them in a RAM ring of
`CONFIG_KFSW_EVENT_RING_DEPTH` records (32 by default), which does not survive a reset.

`kfsw_event_emit()` accepts only these twelve sources.

| Source | Name | Records |
| --- | --- | --- |
| 1 | `boot` | The reset cause |
| 2 | `command` | Every recorded dispatch, with ID, node and status |
| 3 | `ftp` | Completed and failed transfers |
| 4 | `app` | Module events |
| 5 | `fbo` | File based operations |
| 6 | `gndwdt` | Ground watchdog expiry |
| 7 | `resmon` | Stack alerts |
| 8 | `table` | Table file loads, rejections and reverts |
| 9 | `scrub` | Image mismatches |
| 10 | `limits` | Rules that fired |
| 11 | `fwu` | Golden image updates |
| 12 | `health` | 1: health faults; 2: a KISS link that stopped sending, with its name |

IDs and payload layouts are declared in each producer's public header. Payloads
are stored as given. A producer that sends one over a link writes it big-endian.

| Class | Capacity |
| --- | --- |
| Ordinary | `CONFIG_KFSW_EVENT_RING_DEPTH` |
| Reset and lastwords | One additional independent slot each |
| Fault and recovery | `CONFIG_KFSW_EVENT_EVIDENCE_DEPTH` additional slots |

A full class replaces its own oldest record. `events_overwritten` counts ordinary
replacements and `events_protected_lost` protected ones. Both saturate and survive
`event clear`. Emitting is safe from interrupt context.

These events are protected.

- Boot-ready and boot-lastwords
- Ground watchdog expiry
- Low-stack alerts
- Scrub mismatch
- Limits fired
- Health faults
- A KISS link that stopped sending
- Table rejected or reverted

All other events, CRITICAL ones included, use ordinary capacity. Boot evidence stays until
a new report of the same class, an explicit clear or a reset. Committed journal evidence
stays until superseded in its class.

The three `*_EVIDENCE_DEPTH` defaults of four and the one-slot reset and
lastwords reservations are provisional. The Pico W composition provisionally keeps eight
ordinary log messages plus six evidence slots to fit its RAM budget.

## Modules

`kfsw-modules` holds the code for specific devices. Module parameter tables are numbered
50 to 99.

| Module | Table | What it is |
| --- | --- | --- |
| `radio-uhf` | 50 | Holybro SiK UHF radio: identity, status and optional link encryption |
| `temperature-sensor-example` | 51 | The MCU's die temperature, sampled on a work queue; the module to copy |
| `gpredict` | 52 | Pass tracking driven by Gpredict on the ground: rotator bearing and corrected frequency |
| `gpio-ctrl` | 68 | Each enabled line supplies a volatile byte named `gpio_<name>` at its declared offset. Inputs are read-only. |
| `gpio-ctrl` compatibility | 67 | A board button and three LEDs, for bench tests |

The [kfsw-modules README](https://github.com/dgonzalez97/kfsw-modules#readme)
says how a module is laid out and how to add one.
