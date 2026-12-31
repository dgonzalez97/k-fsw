# Services {#services}

[TOC]

## Services

`kfsw-services` provides boot markers, logging, parameters, persistence,
uploadable tables, files, commands, events, health, housekeeping, file based
operations, and firmware updates. The application selects and starts them. The
[kfsw-services README](https://github.com/dgonzalez97/kfsw-services#readme)
lists each one with the Kconfig option that turns it on.

Storage is in `kfsw-platform`. Network services use the router and interfaces
in `kfsw-comms`. For housekeeping and Yamcs, see @ref ground. For uploads and
boot recovery, see @ref firmware_update. The API is in @ref kfsw_services.

## Boot and readiness markers

At startup the boot service reads and clears the reset cause and logs these
markers (see [Logging](#logging) for how markers differ from other messages):

```text
@SERVICES ok failures=0
@BOOT sw=<image version> board=<board target> image=<application|golden> unit=<hardware id> reset=<flags> reset_rc=<result> reset_cause=<name>
@SOURCE <release commit or development>
@READY uptime_ms=<milliseconds>
```

The image version is `git describe` of the `k-fsw` repository when the build
is configured, and `version` prints the same string. `image` is `golden` in the
recovery image. `@SERVICES degraded failures=N` means N services failed to
start. `@READY` marks the end of startup. Release builds set the version and
source commit explicitly; see @ref development.

### Build revisions

`boot_image` identifies the `k-fsw` revision. `boot_revisions` also lists the
platform, services, communications, modules, libcsp and libparam revisions
used in the build, eight hex digits each; `status` prints them one a line:

```text
kfsw:~$ version
K-FSW: v1.0.4-77-g3516c1a
Revisions: app:3516c1a1 plat:049b7289 svc:ed838173 comms:b4289702 mod:ad39ef41 csp:d62491f5 param:c8a7c104
```

Read `boot_revisions` from table 32. A trailing `+` marks a repository with
uncommitted changes at build time.

### Restart count

`boot_count` in table 32 counts restarts across the life of the node. It is
saved only when a parameter snapshot already exists, so after a new flash or
`param clear` every restart counts as the first until `param save` starts the
count.

### Image trials and reverts

Table 32 exposes read-only trial diagnostics. `version` prints them too.

| Offset | Parameter | Meaning |
| --- | --- | --- |
| `0x2c` | `boot_attempts` | Unconfirmed boots recorded for the running image; resets to zero on confirmation and saturates at `4294967294`. |
| `0x29` | `boot_revert_reason` | Last observed revert: 0 none, 1 unconfirmed image replaced with revert pending, 2 unconfirmed image replaced without an observed pending revert. |
| `0x2a` | `boot_trial_valid` | 1 when recovery and the current save succeeded; otherwise 0. |
| `0x3d` | `boot_trial_quarantined` | Rejected records moved to `/kfsw/boot-trial.bad` since startup; saturates at 255 and resets on reboot. |

The service identifies images by their signed SHA256 TLV and records a boot
immediately after storage mount, in `/kfsw/boot-trial.dat`, separate from the
parameter snapshot. A magic and CRC32 validate the record, and a synced
temporary file is renamed over the previous copy, so an interrupted write
leaves the previous copy. A boot that fails before the service records it is
not counted, and an interrupted save can lose the latest increment.

The revert reason is what the service observed: an image it last saw
unconfirmed is no longer running. Reason 1 adds that MCUboot had a revert
pending when that image was last recorded. The record keeps the previous image
identity. Confirming the running image resets the attempt count and keeps the
reason. A confirmation through `boot_confirmed` is saved at once; one through
the MCUboot shell is seen at the next startup.

A record that fails its checks (size, magic, field range or CRC) is moved from
`/kfsw/boot-trial.dat` to `/kfsw/boot-trial.bad`, replacing the previous
rejected record. The error is logged once and `boot_trial_quarantined`
increments. A fresh record starts at one for an unconfirmed image, or zero for
a confirmed image. An error opening or reading the file moves nothing: the
record may be sound, so it stays and diagnostics are invalid for that boot. If
the rename fails, the rejected record stays in place and the original load
error is returned.

Without MCUboot, including on native_sim, or when image identity, storage,
quarantine or saving fails, attempts reads `4294967295`, reason `255` and
validity 0. The quarantine counter remains readable even when diagnostics are
invalid. It is not persisted; the `.bad` file survives a reboot. A power cut
between quarantine and the fresh save leaves `.bad` as evidence, and the next
boot starts a fresh record.

`tests/boot-diagnostics-restart.sh <zephyr.exe>` runs the native_sim ztest
image twice against the same flash file. Power-cut and MCUboot rollback have
not been tested on hardware.

## Housekeeping

Reports collect local and remote parameters. A periodic report keeps its
cadence: a slow collection skips the missed slots instead of catching up.
`hk show` reports attempts and missed slots.

When defining a report, HK asks each remote node for just the parameter tables
the report uses. Each table must fit `CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE`
(64 descriptors on the NUCLEO-L496ZG). If a node ignores the table request,
HK tries the older whole-node list, which must fit the same cache.

All remote lookups for one definition share `CONFIG_KFSW_PARAM_LIST_TIMEOUT_MS`
(10 s by default). A collection has its own `CONFIG_KFSW_HK_REMOTE_BUDGET_MS`
(1 s by default), including any table reloads and value reads. On a slow link,
allow time for a cold cache. Tables of one node stay cached together while they
fit in the pool. Values from several nodes, or from tables that do not fit, are
listed again on every collection, so give those reports more time. Missing values stay
zero and the sample is marked incomplete. Local callbacks and storage drivers
need their own time limits. Redefining a report cancels a collection in progress.

With persistence enabled, report settings are saved on every change. If a save
fails, the shell says the change is only in RAM; retry with `hk save`. A
rejected settings file is kept until a save replaces it. Restoring settings
keeps the existing sample files and their sequence numbers.

If a saved report names a parameter that this image no longer has, only that
report is left out. The others are restored, the log names the report, `hk show`
gives load error -116, and the file is kept until the next save. The same
happens when only the store file of a report cannot be continued, for example
after an image changed the size of a value: the report comes back without its
store, and the old samples stay until `hk store` starts a new file.

A restart needs no other node: a report that reads from one is saved with the
size of each value. Files saved before v1.2.5 have no sizes. If such a file
names another node, startup continues without its reports, `hk show` gives load
error -11, and housekeeping asks that node once a minute until it answers.
Changing or saving the settings before then replaces the old file. An image
older than v1.2.5 refuses a file that holds a report on another node, and
keeps it; reports on local values load in both.

If the other node later lists a value with another size, that value is left
out and the sample is marked incomplete. Define the report again to read it.

### Retrieval classes

A report definition carries a retrieval class from 0 to 7, K-FSW's own
scheme, not Space Inventor's. Class 4 is the default, including for saved
definitions of versions 1 and 2. The class orders retrieval only; it changes
neither what is collected nor when.

Lower classes come down first. Assign reports by the decision the operator must
make, not by the device that produced the values:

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

Define locally with `hk define 0 class=0 3:0`, or remotely with
`hk define 1 0 class=0 3:0` (node 1, report 0). `class=N` precedes the entries;
a value above 7 is refused, and omitting it gives class 4. The `hk_define`
command carries the same prefix in its entry-list argument. `hk show` prints
each definition's class, and read-only `hk_classes` (table 33, offset `0x30`)
holds one byte per report, 255 when undefined. With HK persistence, the
version-3 settings snapshot saves the class with each definition.

Retrieval takes an eight-bit mask in which bit n selects class n: `0x01` is
survival telemetry, `0x0f` classes 0 to 3, `0xff` all eight, zero nothing. The
ground bridge's `--class-mask 0x0f --count 12` asks for up to twelve RAM
samples from classes 0 to 3, lower classes first and newest collection first
within a class, across reports. Collection order holds even if UTC steps
backwards. Count and starting age apply to the selected stream, and a count
larger than the history returns fewer packets. File extraction keeps its
per-report filters and oldest-first order.

On CSP port 14, the existing five-byte request remains version, report, count,
starting age (big-endian u16). Class retrieval uses report 255 and adds a sixth
byte, the mask. Replies are one sample frame per packet, and the frame's
report number identifies its schema. The mask has no relation to CSP packet
priority.

Replacing a definition, including its class, discards its RAM history and
removes its store file. A collection already in progress is cancelled. A sample
recorded under the old definition is never read back using the new schema.

### Reading stored samples back

`hk store <report> <ms>` keeps samples in `/kfsw/hk/report<N>.bin`, a ring of
fixed-size slots where each record is the frame itself: version, report,
sequence, collection time, entry count, flags and the values. `hk stored
<report>` prints a stored record as `hk get` prints a live one.

Once the file is full the oldest slot is overwritten, so the readable window is
the last `CONFIG_KFSW_HK_STORE_CAPACITY` sequence numbers (256 by default).

Changing the interval of a running store keeps its samples. Starting one that
was stopped begins a new file.

A filter narrows what is read or extracted. Each part is optional and a zero
means no bound:

| Filter | Selects |
| --- | --- |
| `from=<seq>` | records at or after that sequence |
| `to=<seq>` | records at or before it |
| `since=<seconds>` | records collected at or after that time |
| `until=<seconds>` | records collected at or before it |
| `skip=<flags>` | leaves out records carrying any of those flags |

Sequence numbers wrap at 16 bits and are compared as a signed difference, so
a range across the wrap still works.

`hk extract <report> <path> [filters]` writes the selected records to a file for
downlink. It has a 20-byte header (magic `KHKD`, version, report, record size,
record count, the first and last sequence, and a CRC32 over the whole file with
those four bytes zeroed), then the records unchanged, so the ground decodes them
with the report definition it already has. The file is written beside the target
and renamed over it, so an interrupted extract leaves the previous one.

Written under `/kfsw/hk` it is downloadable straight away, because file transfer
already serves that directory read-only:

```text
kfsw:~$ hk store 0 60000
kfsw:~$ hk extract 0 /kfsw/hk/pass.bin since=1790744000
kfsw-ops# ftp get 1 /hk/pass.bin /pass.bin
```

The extract runs on the node and needs a report that is being stored, at an
interval of at least `CONFIG_KFSW_HK_STORE_FLOOR_MS` (10000 ms by default).
Without one it fails with `-2`.

An extract counts the selection before writing and refuses with `-EAGAIN` if
the ring moved between the two passes.

## File based operations

`fbo run <name>` runs the commands in a procedure file, `fbo stop` ends the
run, and `fbo status` shows what it did. `fbo stop 2 <pin>` ends the run on
node 2, also while it waits or refuses other commands. A command that never
returns cannot be stopped this way; `reboot` can still restart the node. The
file is `/procedures/<name>` under the FTP root, `/kfsw/ftp/procedures` on the
node, so it is uploaded like any file:

```text
ftp put 2 /procedures/check-in.txt /procedures/check-in.txt
fbo run check-in.txt
```

File size, line length and scanned bytes are limited, and comments count toward
the scan limit. An I/O error stops the procedure. Examples to copy are in
[tests/procedures/examples](https://github.com/dgonzalez97/k-fsw/tree/main/tests/procedures/examples);
the FBO smoke test runs each of them.

```text
on-error continue
noop
info
on-error stop
wait 1
if-event 9 9 skip
noop
```

`on-error` chooses whether a failed line stops the run, `wait` pauses, and
`if-event <source> <id> skip` skips the next line unless that event is in the
event record. There are no loops or jumps. A command that returns
`ACCEPTED` lets the procedure continue. It confirms the request was
accepted. Check the effect separately before relying on its completion.

`wait-until <unix-seconds> <late-tolerance-seconds>` waits on the existing UTC
clock. For example, `wait-until 1900000002 1` permits a step at that UTC second
or up to one second late. The target range is 1 to 2147483647, matching the
CSP clock. Set the clock before starting the procedure.

The initial wait and late tolerance must not exceed `CONFIG_KFSW_FBO_WAIT_MAX_S`
(default 600 seconds). UTC is checked every 100 ms. A forward step may make the
line due or too late; a backward step keeps waiting, with a monotonic deadline
of at most the configured maximum from entry. An unset/failed clock aborts the
line, including if it becomes unset while waiting. `fbo stop` wakes the wait
immediately; it cannot be bypassed by `on-error continue`. Other errors follow
the procedure's `on-error` policy. A pending wait is lost at restart.

On Pico W the stock profile disables ticketed retries because it has no
configured secure random source. Remote releases send a single request.
After a timeout, check the remote state before resubmitting a command.

### The time-tagged queue

Queued commands can run after the ground link closes. On a test node
with an empty queue, enter both `add` commands within 60 seconds.

```text
fbo sched add +60 0 "noop"
fbo sched add +60 0 "noop"
fbo sched list
fbo sched status
```

The second add returns `index=0 repeated=yes` and the list shows one entry.
The queue suppresses duplicates only while the matching entry is `scheduled`
or `running`. The time specification (relative delay or absolute UTC),
destination and command text must all match. Once the entry finishes, the
same add can schedule another execution. If a reply is lost, check
`fbo sched list` and the target state before submitting the command again.

`+seconds` uses the monotonic clock and counts from the first accepted add.
Changing the wall clock leaves that delay unchanged. For an absolute UTC
second, use a time such as `@1900000000`. The scheduler refuses absolute
entries with `-ENODATA` while the clock is unset. The destination follows
the time. Use `0` for this node. A node cannot schedule its own restart or
another irreversible local command because no caller is present to
authorize it at release.

Use the slot number from `fbo sched list` to cancel a scheduled entry, for
example `fbo sched cancel 0`. `fbo sched clear` removes all entries except
those already running. The ground can also use `fbo_sched_add`,
`fbo_sched_cancel` and `fbo_sched_clear` over CSP.

`fbo_sched_hash` is the CRC32 of the entry hashes in slot order. Use it to
compare queue contents. A change in execution status alone leaves it unchanged.

The deadline is the due time plus `fbo_sched_latency_s` (default 60 seconds).
Saving the `running` entry, waiting for a handler or the remote client, and
preparing a ticket all count. The scheduler checks the clock again just
before calling the local handler or handing the first execution request to
CSP. Admission at the deadline is allowed. If this final check falls after
the deadline, the scheduler marks the entry `overdue` (`-ETIME`) without
dispatching the command.

Relative entries expire even 1 ms past the limit. Absolute entries use whole
UTC seconds. If UTC is lost or steps back before the due time during
admission, the entry returns to `scheduled` or becomes `failed` if that
change cannot be saved.

Delivery, execution and replies can finish later. After handoff the full
reply timeout applies, and expiry stops further retries. The scheduler
never repeats an irreversible execution request. A lost reply leaves its
outcome unknown (`cmd=8`). Check the target state before issuing a new
command. The release count includes attempts. Use `fbo sched list` to see
the entry status and command result.

With CSP commands enabled, the service refuses a latency below the command
reply timeout, rounded up to whole seconds.
`CONFIG_KFSW_FBO_SCHEDULE_BURST` (default 1) bounds how many entries one pass
releases, so a forward clock step does not release everything at once.

The queue is a fixed array of `CONFIG_KFSW_FBO_SCHEDULE_ENTRIES` slots (8 by
default). A finished entry keeps its slot, so its result can be read, until it is
cleared or the queue is full: then a new entry takes the slot of the oldest
finished one. Entries still waiting or running are never replaced, and a queue
full of those refuses with `-ENOSPC`. Cancelling an entry that has already run
returns `-EALREADY`.

With `CONFIG_KFSW_FBO_SCHEDULE_PERSIST` (on by default), the scheduler writes
a versioned, big-endian record with a CRC32 to a temporary file, then renames
it over `/kfsw/fbo-schedule.dat`. The record holds absolute entries only. If
saving an add, cancel or clear affecting a scheduled absolute entry fails, the
queue stays unchanged. A relative entry stays in RAM: a reset ends it anyway, so
a limits rule that releases often does not wear the flash. The scheduler logs
and counts save failures.

The `released` event (event 4 of the fbo source) is recorded just before the
command is called, so a command that never returns still leaves its trace. The
last deadline check comes after it. If that check stops the entry, the command
did not run: an `overdue` event (event 5) follows, or the entry goes back to
`scheduled` and is released again later.

With persistence enabled, the scheduler must save an absolute entry as
`running` before dispatch. If that save fails, the entry reports `failed`
and the command does not run. The scheduler saves the result after dispatch.
If this last save fails, the file can still say `running` even when the
command succeeded. Check the target before adding the command again.

At boot the record is read back, and this policy (provisional) decides what
happened to each entry while the node was down:

| Saved as | After the reset |
| --- | --- |
| scheduled, relative | `dropped`, reported, never released. Only firmware that still saved relative entries leaves one |
| scheduled, absolute | waits for UTC, then follows the same admission deadline as before the reset |
| running | `failed` with outcome unknown: the command may have taken effect, so it is never released again |
| completed, failed, overdue, cancelled | unchanged, until cleared or replaced by a new entry in a full queue |

A relative entry is gone after a reset, whatever its state, and no event says so.

A damaged, truncated or unknown record is ignored with a warning and the queue
starts empty. Event 8 of the fbo source reports a dropped entry, event 9 a
release cut by a reset, and event 10 an ignored record. `fbo sched status`
shows `dropped` and `save failures`. Without persistence the queue is RAM
only and a reset clears it.

Table 34 carries the queue state: `fbo_sched_entries`, `fbo_sched_scheduled`, `fbo_sched_overdue`,
`fbo_sched_clock_set`, `fbo_sched_next_due_s`, `fbo_sched_next_due_utc`,
`fbo_sched_releases`, `fbo_sched_refusals`, `fbo_sched_overdues` and
`fbo_sched_hash`.

## Persistent event journal

`CONFIG_KFSW_JOURNAL` adds a fixed-size journal to the storage volume. The
Linux and Pico W images enable it. It accepts events from every source, boot
through limits. Explicit protected evidence bypasses the severity filter; other events must meet
`CONFIG_KFSW_JOURNAL_MIN_SEVERITY` (1, warning, by default). The text log and
the RAM event ring are separate.

```text
journal stats
journal tail 0
journal time 0
journal tail 2 0
```

Age 0 is the newest committed record. `journal tail` returns boot identity,
source, event ID, severity and the original payload in hex. `journal time`
returns the journal sequence, the event uptime in microseconds, UTC and its
validity. Uptime is taken with the event; the writer samples UTC. New records
shift the ages, so read `journal time` before and after the tail and check the
sequence is unchanged. The C read API returns all fields of one record. Reads
consume nothing.

The writer wakes every `CONFIG_KFSW_JOURNAL_FLUSH_MS` (1000 ms by default)
and drains at most `CONFIG_KFSW_JOURNAL_QUEUE_DEPTH + 2 +
CONFIG_KFSW_JOURNAL_EVIDENCE_DEPTH` (22 by default) records per batch,
writing and syncing each on its own thread. The emitter makes no filesystem or
wall-clock calls. A full queue drops incoming events and increments `drop`.
Boot-ready and retained lastwords reports each have a separate admission slot
and are queued once per boot. Duplicate submissions are ignored. A failed
insertion clears the duplicate bit so an explicit resubmission can retry. A repeated start allocates no new boot identity and
no second writer.

`/kfsw/journal.bin` holds `CONFIG_KFSW_JOURNAL_CAPACITY` ordinary records
(128 by default), two boot slots and `CONFIG_KFSW_JOURNAL_EVIDENCE_DEPTH`
fault/recovery slots (four by default): 134 checksummed 72-byte slots and a
16-byte header, at most 9664 bytes plus filesystem metadata. The queue and one pending record are in RAM
only.

At restart the journal validates the header and each slot, skips records with
bad checksums or incomplete trailing data, and resumes after the largest valid
sequence. A power cut while the file is first created leaves it empty, and the next
boot creates it again. It never reformats a corrupt or incompatible header. Capacity is in
the header, so changing it needs a compatible journal. New files use header
version 2 with unchanged 72-byte record encoding. Version 1 files with the
configured ordinary capacity remain readable and grow into the added slots.
Older surplus evidence is retained until its space is needed; rotation keeps
at least each class's newest quota. Downgrading a journal written by this
version is unsupported. Incompatible or corrupt headers are kept for retrieval,
not erased. Boot identities continue from
the retained history and restart at one on a new volume.

A failed write keeps the pending record and retries its slot after a rescan, so
a failed sync does not create two entries; later events can fill the queue and
be dropped meanwhile. `journal_stats` reports queue depth, drops, write errors,
damaged slots found at the last recovery, readiness and the last error. Records
queued or in progress are lost at power failure. Native fault tests cover these
cases; power-cut testing on hardware is pending.

`journal stats` also invokes `journal_admission` and `journal_retention`.
Their separate bounded replies report invalid inputs, severity filtering,
ordinary and protected queue refusals, and ordinary and protected disk
replacements. `drop` remains the sum of invalid and capacity refusals.
Counters saturate. Disk replacement counters describe this process and survive
its recovery rescans; they restart at process startup. A write error is counted
separately. A failed or interrupted write can lose the slot being replaced;
reservation does not make an uncommitted record durable.

## Logging {#logging}

Code reports what happened through the log, not with `printk`. A file names
its module once and calls the macro for the level:

```c
#define KFSW_LOG_MODULE KFSW_LOG_MODULE_RADIO
#include <kfsw/services/log.h>

kfsw_log_info("Radio session to node %u established", peer);
kfsw_log_error("Radio protection not started: %d", result);
```

Shell output answers the operator who typed a command; a log records what the
node did, whether anyone asked or not. Shell handlers print with
`shell_print`, and everything else logs. A message reaches the console, the
history described below and, over CSP, the ground.

Two kinds of line go through the log with rules of their own:

- **Markers.** `@SERVICES`, `@BOOT`, `@SOURCE` and `@READY` are written with
  `kfsw_log_marker()`. No level hides them, and they are printed without a
  level tag so the line still starts with the marker that scripts look for.
  The history keeps them like any message.
- **The CSP packet trace.** With `csp debug on`, libcsp reports every packet;
  each line is logged at INFO under the `csp` module, without libcsp's
  colours. Leave it off on a busy link: it fills the history quickly.

A node that starts logs, among others:

```text
[INFO] CSP initialized as node 1
[INFO] CSP router started
[INFO] Ground watchdog started, timeout 86400 s, armed
@SERVICES ok failures=0
@READY uptime_ms=0
```

Messages have four levels: DEBUG, INFO, WARNING and ERROR.
`CONFIG_KFSW_LOG_MIN_LEVEL` removes the lower levels from the build. At
runtime `log_level` sets a global level and `log_levels` one per module; a
message has to pass both. An invalid level is rejected.

Each message is printed as one console line, with newlines replaced by
spaces. Lines are coloured by level: errors red, warnings yellow, info white
and debug dim. The colour codes wrap the whole line, so `[LEVEL] message`
stays intact for scripts. `log_color` turns colour off.

`CONFIG_KFSW_LOG_SHELL=y` also sends messages and markers to active shell
sessions. It is off by default and in every target; `config/profiles/log-shell.conf`
enables it through `KFSW_EXTRA_CONF_FILE`. `param set log_shell 0` stops the
mirror and `param set log_shell 1` resumes it. The parameter is a u8 at table
25 offset `0x0d`, live, not persistent, and starts at 1. Messages before the
shell is ready and messages from interrupt context reach only the console.

`CONFIG_KFSW_LOG_HISTORY` keeps the most recent K-FSW messages in a RAM ring
(`CONFIG_KFSW_LOG_HISTORY_DEPTH`, 32 ordinary records by default, 1 to 128),
plus separate reset and lastwords slots and `CONFIG_KFSW_LOG_HISTORY_EVIDENCE_DEPTH`
fault/recovery slots (four by default). Each
record keeps the message as a cbprintf package: the address of its format
string, the arguments, and any strings that were in RAM. The text is rebuilt
when read. Each record has a 128-byte payload plus metadata. A message too
long to package is kept as text, cut at 127 bytes and marked truncated.
`log history` prints up to 32 records locally, and `log history <before>` the
ones before that sequence. On the L496 the ring holds 96, so messages from
before a reset are still there after the 42 or so of the new start. Each line
has the sequence, uptime in milliseconds, module, severity and up to 191 text
bytes. Log filters apply before retention. Zephyr logs, driver output and shell
responses are not captured.

`@BOOT` and the previous run's lastwords text use explicit protected capture
independently of log level. Ground watchdog expiry, low-stack alerts, scrub
mismatches, limits releases and table-file rejections use the fault log pool.
Severity alone grants no reserved space. The oldest message in the same pool
is replaced on exhaustion. The reset and lastwords slots each retain the latest
report, until the next report of that class or invalidation of the retained image.

`log history` and full remote reads select at most 32 retained sequence IDs,
including protected records before filling with the newest ordinary messages.
Smaller remote reads select the newest requested records. The returned range
can contain gaps; readers use the selected IDs and report a changed read if
one disappears. Text and dictionary wire encoding are unchanged.
`log_history_lost` counts ordinary retention replacements and `log_evidence_lost`
counts protected replacements; both are read-only saturating parameters.
`log_dropped` still counts runtime filtering. The local history prints both
replacement counters. Retained header version 4 validates this layout; an old
header, image mismatch or bad CRC starts an empty history. These counters
survive only as long as that retained header does.

### Debugger text mirror

`config/profiles/log-semihost.conf` copies each K-FSW console line, as
rendered with severity, colour escapes and newline, to a semihosting sink in
the platform layer. The UART console is unchanged. Markers are included, Zephyr
logs, driver output and shell replies are not. The profile does not use
`CONFIG_LOG_BACKEND_SEMIHOST` and does not change remote dictionary export.

From the workspace root, build the reference NUCLEO-L496ZG image:

```bash
./k-fsw/tools/build.sh nucleo_l496zg --semihost
./k-fsw/tools/debug.sh nucleo_l496zg
```

`--semihost` appends the profile to any `KFSW_EXTRA_CONF_FILE` list and
keeps the normal target directory used by `debug.sh`. Run
`./k-fsw/tools/build.sh nucleo_l496zg` again without the option to remove
the cached profile. To keep the debug image separate, use
`--profile log-semihost` and point `debug.sh` at that directory.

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

The sink calls Zephyr's `semihost_write` with stdout handle 1. Zero unwritten
bytes is success; a partial write or an error is dropped without retry or
recursive logging, and a concurrent mirror attempt is skipped.

The guard reads CMSIS DHCSR C_DEBUGEN on mainline Cortex-M and skips the call
when no debugger is attached, in a handler, with interrupts masked, or in
unprivileged thread mode. Cortex-M0/M0+, TrustZone and non-Cortex-M targets
return unsupported. The guard sees an attached probe, not whether its
semihosting handler is enabled, which is why step 2 comes before the image
runs. A detach can race the guard.

The overhead has not been measured. Each line halts the core for a host write,
and host latency has no bound. Do not enable the profile in flight builds; the
normal build compiles out the sink and the mirror. Native tests cover the sink
policy, text and failed or partial writes through linker wrappers; register
behaviour and detach timing need hardware and have not been tested.

### Remote log

`CONFIG_KFSW_LOG_REMOTE` serves the history, and the journal when
`CONFIG_KFSW_JOURNAL` is set, on CSP port 16 with CRC32. Another node reads
them from its shell:

```text
kfsw-ground# log remote 1 8          # newest 8 messages of node 1
kfsw-ground# log remote 1 32 2       # warnings and errors only
kfsw-ground# journal remote 1 10     # newest 10 journal records
```

Reads are bounded (1 to 32 records), do not remove anything, and do not need
UTC. An event saved during a journal read does not shift or skip records. A node that does not answer within `CONFIG_KFSW_LOG_REMOTE_TIMEOUT_MS`
(3000 ms) is logged as a warning.

The serving node's `log_remote_format` parameter picks how messages travel.
Text remains the compiled default. To start in dictionary mode, add this to an
extra configuration alongside `config/profiles/log-remote.conf`:

```text
CONFIG_KFSW_LOG_REMOTE_DEFAULT_DICTIONARY=y
```

`CONFIG_KFSW_LOG_REMOTE_DEFAULT_TEXT=y` selects text. The choice sets the
initial value and the reset default; a restored persistent value takes
precedence, and a write to `log_remote_format` applies at once.

The formats are:

| Value | Format | On the requesting shell |
| --- | --- | --- |
| 0 | text, formatted on the serving node, at most 190 bytes | the message |
| 1 | dictionary: the package as held plus a four-byte IEEE CRC32 | `pkg=00000000:<hex> crc32=<hex>` |

Dictionary records are smaller on a radio link and carry no text. Decode a
capture on a host with the ELF of the exact image that sent them:

```bash
./k-fsw/tools/ground/log-decode.py --elf build/nucleo_l496zg/zephyr/zephyr.elf capture.txt
```

It reads the format strings from the ELF and the package with Zephyr's
dictionary parser, and prints each line with the text in place of the package
and CRC only when the CRC agrees with the node-rendered string. The CRC covers
at most 191 bytes, with CR/LF replaced by spaces and without the terminating NUL.
A missing, malformed or different CRC leaves the record marked `not decoded`
and the decoder exits 1. The CRC compares rendered text, so a different image
that renders the same text also passes.

An old node sends packages without a CRC; a new decoder refuses to decode them.
Text mode remains usable. A new node's dictionary reply has a four-byte trailer
that an old requesting node rejects as malformed. A new requesting node prints
`pkg=00000000:<hex>`, and the `00000000:` guard makes an old decoder fail on a
four-byte package. Dictionary mode needs a new requester and decoder; text mode
works in both directions.

The Linux composition enables the service; other CSP compositions can use
`config/profiles/log-remote.conf`. Start the server after the CSP router.

`CONFIG_KFSW_LOG_HISTORY_RETAINED`, on by default, keeps the ring outside
`.bss` so a reset that preserves RAM leaves the messages that explain it
readable, and sequence numbers continue rather than restarting. The ring
carries a magic, a version, the depth, the record size and a CRC32, all
checked on first use, together with an identity of the running image, since
a package points into it. A ring that does not belong to the running image
starts clean. Each record has its own CRC32, also checked on first use: one
that was damaged, or was being written when the reset came, is dropped and the
others stay. A power cycle clears the ring. Set the option to `n` for a ring that always starts
empty.

## Parameters

Parameters are named, typed values grouped in tables. Each service or module
defines its own table, with the storage, validators and change callbacks. The
application passes the enabled tables to `kfsw_param_init()`, which checks
them and builds a sorted index. Persistence and the CSP adapter use the same
index.

Validators check values without changing hardware or owner state. A scalar
`apply` callback performs work that can fail before storage is committed; its
errno reaches the local caller. `changed` runs after a successful write and
cannot reject it. Registry initialization copies defaults without calling
`apply`, so it does not drive GPIO before the module initializes.

```text
KFSW_PARAM              local tables and API
KFSW_PARAM_PERSISTENCE  needs KFSW_PARAM and KFSW_STORAGE
KFSW_PARAM_CSP          needs KFSW_PARAM and KFSW_CSP
KFSW_FTP                needs KFSW_STORAGE and KFSW_CSP
```

`KFSW_PARAM` does not need CSP; `tests/param-local-smoke.sh` builds a
local-only composition.

### Tables

A parameter is addressed by table and offset. Table numbers are split by the
layer that defines the table, which `param whichtables` shows in its `layer`
column:

| Numbers | Used by |
| --- | --- |
| 0 | Reserved, never valid |
| 1-24 | Application, platform and comms |
| 25-49 | Services, one table each |
| 50-99 | Modules |
| 100-255 | Reserved; rejected by the current registry |

On the wire the table is the high byte and the offset the low byte. Offsets
are unique inside a table. Names are unique on the node and up to
`KFSW_PARAM_NAME_MAX` (32) characters; a longer name is refused at
registration. Each name starts with the short name of its table or owner, such
as `board_node_id` or `csp_route_table`.

A renamed parameter keeps its old name in the definition's `former_name`. A
local get or set, a stored snapshot, and a lookup by name from another node
still find it under that name; listings show only the current one. A former
name counts as a name, so it may not belong to another parameter. The ICD
lists it beside the current name.

`KFSW_ICD_VERSION` in `parameter.h` numbers the interface the ground sees, and
the node reports it as `param_icd_version`. It goes up once for each change a
ground tool has to follow.

A definition set carries a `description`, one line saying what the table
holds, which `param whichtables` prints in its `holds` column. Give a new table
one.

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
| 67 | module | `button` | `kfsw-modules/button-test/parameters/` |

A table is registered only when its service or module is enabled. The `fwu`
table is read-only except for the FWU lite timeout and retries. Core tables
are in the application because the platform and comms layers cannot depend on
the parameter service.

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

A definition with a change callback, or flagged live, applies at once. Writing
a `b` parameter prints that a reboot is needed. The service tables below use
the same letters.

### Strings and arrays

A `KFSW_PARAM_STRING` holds up to `CONFIG_KFSW_PARAM_STRING_MAX` bytes (104 by
default) including the terminator, and a longer write is refused. A
`KFSW_PARAM_DATA` array is always written whole and validated as a whole.
Reads and writes use caller buffers; nothing is allocated.

### Sampled values

`sample` refreshes a value before a local or remote read. It runs under the
table lock and must not call the parameter API.

Remote writes use `kfsw_param_read_stored_entry()` to skip sampling, which
would otherwise overwrite the incoming value before `changed` applies it.

### Console echo and colour

`echo_enabled` in table 28 is off by default, so a scripted session does not
show each command twice. Turn it on to see what the console received, for
example when checking tab completion. The prompt colour is set at run time
because a Kconfig string cannot hold an escape sequence.

### Build-time settings

`ftp_root` is read-only because the path resolver uses a compile-time string.
`ftp_chunk_size` can only be lowered, since the transfer buffer is sized at
build time. `fwu_lite_block_size` is read-only for the same reason. The radio
table reports `uhf_link_state` as `unknown` because the module does not query
the modem.

### Remote parameters {#remote-parameters}

`CONFIG_KFSW_PARAM_CSP` adds `parameter_csp.c` and the parts of
[libparam](https://github.com/spaceinventor/libparam) it needs. The local
tables are served on CSP port 10 (values) and 12 (descriptors), and the client
caches the descriptors of one remote node.

```text
kfsw:~$ param get 2 log_level
kfsw:~$ param set 2 log_level 2
kfsw:~$ param listall 2
```

A named read asks the node for that one descriptor and then the value. A node
that doesn't answer the lookup is read by downloading its whole descriptor
list. The list is downloaded one indexed descriptor at a time and checked with
a table CRC, so a failed download leaves no partial cache. A request that gets
no reply within `CONFIG_KFSW_PARAM_TIMEOUT_MS` is sent again, up to three times
for a list entry and twice for a name, so one lost packet does not cost the
table. `CONFIG_KFSW_PARAM_LIST_TIMEOUT_MS` (10000 ms) limits the download of one
table's descriptors. `testbench/profiles/nucleo-testbench.conf` raises it to
40000 ms, because a listing takes about 35 s over that bench's 57600 baud radio.

The cache holds `CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE` descriptors. A worker
handles value requests. When its queue is full, the server drops the request
and increments `param_requests_dropped`.

By default, PARAM accepts unsigned requests. With
`CONFIG_KFSW_CSP_HMAC_REQUIRE=y`, the value callback drops unsigned PUSH
requests and incoming PULL responses that update cached peer values. Each
drop increments `param_requests_dropped` without a reply, value change or
autosave. Unsigned PULL, PULL_ALL and descriptor requests still work.
libcsp discards invalid tags before the callback. Signed writes still
undergo parameter validation and the check of the PIN where one is needed.

Remote reads retry only `-ETIMEDOUT`, with at most three total read attempts
inside the caller's original deadline, including mutex waits. The default
budget is `CONFIG_KFSW_PARAM_LIST_TIMEOUT_MS + CONFIG_KFSW_PARAM_TIMEOUT_MS`
(10000 + 1000 ms). A retry may request earlier batches again, so the values are not one
snapshot. Other errors return at once. Remote writes are single-shot.

On the requesting node, read-only `param_read_resends` (table 26, offset `0x20`,
wire ID `0x1a20`) counts extra request packets sent during read retries,
including descriptor and table requests. It starts at zero each boot, saturates
at `4294967295` and survives service restarts. It does not tell request loss
from reply loss, congestion or server drops. FWU's `resent` count is separate.

Each node validates the complete remote write before applying it. A request
containing a fallible scalar must contain exactly one value, including repeated
writes to the same parameter; batches of other values are accepted. A rejected
write keeps the previous value, and a failed application gets no success
acknowledgement. Cached peer values never run local appliers.

### Defaults, save and load

The service restores snapshot values over the compiled defaults at boot.
A successful `param set` updates RAM and runs the change callback. With
`param_autosave` on (the default), a request that updates a snapshot value
saves the entries changed by that request. A failed save is logged and counted. The accepted
value remains live in RAM.

`param_persistent` counts parameters marked persistent, including those
stored by their owner. The snapshot commands leave owner-managed storage
alone. See @ref persistence for memory choices and fallback behavior.
Check `param_save_failures` and verify the value before restarting.

| Command | RAM | Saved snapshot |
| --- | --- | --- |
| `param set <name> <value>` | Changed | Written for snapshot values with autosave on |
| `param verify [node] <name>` | Compared with saved value | Read only |
| `param save` | Unchanged | Replaced |
| `param persist <table>` | Unchanged | Replaced, with a count for that table |
| `param load` | Updated from valid entries | Unchanged |
| `param defaults` | Snapshot values back to defaults | Unchanged |
| `param clear` | Unchanged | Deleted |

## Parameter persistence

The snapshot is `/kfsw/params/parameters.dat`, written through
`/kfsw/params/parameters.tmp`. It has a 20-byte header (magic `KPAR`, version
1, sizes, entry count and CRC32) followed by an entry for each included value.
Each entry holds the name, type, length and big-endian value. The file is
limited to 2048 bytes and 64 entries. In table 26, `param_persist_max_bytes`
gives the byte limit. `param_persist_bytes` gives the size of the most
recently saved or loaded snapshot. It keeps its value after `param clear`.

Loading checks size, structure, names and CRC before anything is applied.
A duplicate name, a name containing a zero byte or two names for the same
entry invalidate the file before any callbacks run. Unknown
names and entries with a different type are skipped, so another image version
keeps the values it understands. A bad snapshot is logged, the compiled
defaults stay, and startup continues. The filesystem is not reformatted.

A save writes and syncs the temporary file and then renames it over the active
file. If a step fails, the temporary file is removed and the previous snapshot
stays. The CRC catches corruption; it is not authentication.

### What may be persistent

A snapshot is restored as a whole, so a restored value that calls back into its
owner can fail in the middle of the restore. Registration therefore refuses a
parameter that is persistent and has an `.apply` callback, with `-EINVAL`
naming the parameter. One such entry would otherwise make every other
persistent value in the snapshot unrestorable.

`KFSW_PARAM_FLAG_OWNER_STORE` is the exemption. It marks a parameter whose
owner keeps the value somewhere else, and the restore skips it, so the owner
may be both persistent and fallible. `boot_attempts_left` and
`boot_attempts_max` in table 32 are the canonical pair: persistent, with an
`.apply` that can fail, and held in the platform boot store rather than the
snapshot.

Read-only and persistent needs no exemption: `boot_count` is saved in the
snapshot and refused to a writer.

`kfsw_param_init()` applies the rule at registration, so a composition that
breaks it fails on the bench, not at restore.

## Parameter tables as files

The node restores the shared snapshot at boot, leaving owner-managed values
such as the boot attempt budget alone. A table file addresses one table.
Create it on the ground or with `table dump` on the node, then apply it with
`table load`. Both file formats use the same value encoding.

```text
  ground            node
  edit a file  ->   ftp put   ->  table check <path>   nothing applied yet
                                  table load  <path>   all of it, or none
                                  table revert         the replaced values back
```

The file has a 20-byte header (magic `KTBL`, version 1, payload size, entry
count, the table identifier and a CRC32) and then one entry per value: the
offset within the table, the type code, the length and the big-endian value.
`CONFIG_KFSW_TABLE_MAX_ENTRIES` (16 by default) caps the entries in a file and
sizes the read buffer and the values held for a revert.

A load is refused whole. Before anything is written the service checks the
header and the CRC, then every entry: the offset has to name a parameter in that
table, the type code has to be the one that parameter is written as, the length
has to match it, the parameter must not be read-only, the same offset must not
appear twice, and the parameter's own range check has to pass. The first entry
that fails stops the load and is reported by position, offset and errno.
Nothing is applied, so the table stays as it was.

A successful load keeps the values it replaced, and `table revert` puts them
back. Only the most recent load can be undone, and only once. The held values
do not survive a reset, so follow a load that must outlive one with
`param save`.

A file containing a fallible scalar must contain only that value, and the same
holds for a revert. A failed load returns the application errno and keeps the
previous revert state; a failed revert can be retried. A revert does not undo
any physical effect.

`table dump <table> <path>` writes the current writable values. The command
reports separate counts for values the file format cannot encode and values
that need their own file because they have an apply callback. Read-only
parameters are excluded from both counts. If only one parameter is writable,
as with `fbo_sched_latency_s` in table 34, its callback can run on load.

If every writable value is skipped, the dump returns `-ENOTSUP` and leaves
any previous file untouched. This happens with the button-test LEDs. A missing
table or one with no writable values returns `-ENOENT`. Check the dump result
before fetching the file. A later load can still fail validation or application.

To change a table, follow these steps.

1. Run `table dump 34 /kfsw/ftp/tables/fbo.tbl` on the node and fetch the file
   with `ftp get 2 /tables/fbo.tbl /fbo.tbl`. The `table` commands take the full
   path; file transfer starts at `/kfsw/ftp`.
2. Edit the value on the ground and upload the file with `ftp put`. The first
   dump creates `/tables`; without one, run `ftp mkdir 2 /tables`.
3. Run `table check <path>`, then `table load <path>`.
4. Check the result with `table show`; undo with `table revert` if needed.

Table 37 reports the state, the last file, and the load, rejection and revert
counters.

## Storage

K-FSW mounts a [LittleFS](https://github.com/littlefs-project/littlefs)
volume in flash at `/kfsw` and, where the composition has a RAM disk, a
scratch volume at `/kfsw/tmp` that `kfsw_storage_tmp_mount()` formats at every
boot: 32 KiB on Linux and the NUCLEO, 16 KiB on the Pico W. The platform layer handles init, mount, unmount and capacity. Once it is mounted, services use the normal Zephyr
[filesystem API](https://docs.zephyrproject.org/4.4.0/services/file_system/index.html).

The partition is selected with the `kfsw,storage-partition` devicetree
property. The NUCLEO-L496ZG uses the last 64 KiB of its 1 MiB flash:

```text
0x00000000                     0x000F0000         0x00100000
|------------------------------|------------------|
| application, 960 KiB         | LittleFS, 64 KiB |
|------------------------------|------------------|
```

`CONFIG_USE_DT_CODE_PARTITION=y` keeps the application out of the storage
region. native_sim uses a 256 KiB partition backed by a host file,
`build/linux/kfsw-storage.bin` when started with the runner. The FRDM-K64F profile keeps
storage disabled. Pico W uses its own persistent and scratch layout; see
@ref targets.

### Mount and format

The first mount uses `FS_MOUNT_FLAG_NO_FORMAT`. If LittleFS reports the
partition as corrupt (`EFAULT`), the whole partition is scanned. A fully erased
partition is formatted and mounted; anything else is reported as an error and
left as it is. Services that need storage report their own errors when it is
not mounted.

### One filesystem, two block layers

LittleFS is the only filesystem K-FSW mounts, on every target. What lies
under it changes with the flash. LittleFS keeps directory metadata in a pair of erase blocks, so a partition
needs more than two of them to hold a directory tree at all: measured on the
hosted image, two and three 256 KiB blocks both fail on the first directory
with `-28`, the F746's four 32 KiB sectors fail on the second, and 4 KiB blocks
work. The STM32F746 has 256 KiB sectors, so LittleFS cannot sit on its internal
flash directly.

The ZMS disk below presents Zephyr's ZMS subsystem as a `disk_access` device,
with small logical sectors over the large physical ones. The mount path, the
platform storage API and the services are the same on both boards. The L496,
whose 2 KiB pages suit LittleFS, stays on flash directly.

### Optional ZMS block translation

`config/profiles/f746-zms-storage.conf` and
`config/profiles/f746-zms-storage.overlay` opt into the platform ZMS disk.
Use them with the shared `f746-recovery-flash.overlay` map, after
`f746-minimal.conf`. No target enables this backend by default.
The selected partition must contain two erase-aligned physical sectors;
the F746 map reserves `[0x80000, 0x100000)`, two 256 KiB sectors.

The disk exposes 48 sectors of 4096 bytes (192 KiB before LittleFS overhead).
Logical sector N uses ZMS ID N+1. ZMS owns append, recovery and compaction;
the adapter serializes access and checks complete records with data CRC.
The mandatory `tools/zephyr-patch.sh` correction propagates close-ATE write
errors before ZMS advances to another physical sector.
During mount, the adapter checks the unused gap between the last recorded
data block and the next allocation entry. It skips partially written blocks
left by an interrupted write. A scan error leaves the disk unavailable.

On boards with a separate NVS boot budget, a failed sector close invalidates
the mount. This prevents a second write from treating a rejected close as
permission to erase the page holding the boot records. Remount before
attempting another update.

Writes are synchronous. A multi-sector request validates its complete range
before writing, but it is not atomic: earlier sectors can persist when a
later sector fails. After a write error, unmount and reinitialize before
using the disk again.

Before ZMS mount, the adapter scans the partition and recognizes the pinned
Zephyr 4.4.3 version 1, 32-bit-ID empty-sector headers. Blank media may be
initialized. Unknown nonblank media, unsupported valid headers, and media
with all headers destroyed are refused without writes. This guard is tied
to the pinned on-media format; check it when updating Zephyr. LittleFS may
format only when every logical sector is erased.

The profile also enables persistent parameters and FTP in the A image. Keep it
out of the golden image, which uses the recovery uploader and never mounts the
file region. Check each build's fit with the linker memory report and the
`zephyr.signed.bin` size against the 256 KiB A partition. No firmware update or
recovery writer uses this disk.

The native suite is `tests/unit/platform_storage_zms`. Erase stalls, wear,
watchdog margins, UART and CAN behaviour and power-loss behaviour have not been
measured on the F746.


## File transfer

K-FSW FTP is the project's own protocol and is not compatible with Internet
FTP, FTPS, SFTP or TFTP. It supports list, stat, mkdir, rm, put and get. The server
listens on CSP port 9 and requires RDP and CRC32. Each message has a 24-byte
header with the request ID, offset, total size and file CRC.

Remote FTP read-only refusals (`/hk` and `/boot`) use wire status 13 and
return `-EROFS`, like local refusals. Existing status numbers are unchanged;
older clients map the new status to `-EIO`. The FTP client returns this errno
to shell callers. Failed put/get transfers also record positive errno 30 in
transfer failure events and increment failure counters. Mkdir and rm have no transfer event.

`ftp rm [node] <path>` removes one file or empty directory and frees its storage.
Directories with entries are refused without deleting their contents. The storage
root is never removable. A missing path returns `NOT_FOUND` (`-ENOENT`). A non-empty
directory returns `-ENOTEMPTY` locally and remotely.

Paths are virtual and rooted at `/kfsw/ftp` on each node:

```text
FTP path              Zephyr path
/build/sample.bin     /kfsw/ftp/build/sample.bin
/exchange/result.dat  /kfsw/ftp/exchange/result.dat
```

Paths are up to 96 bytes. Relative paths, empty components, `.` and `..`,
backslashes, control characters and embedded NULs are rejected. The sandbox
confines paths; it does not control access. Three more roots sit beside it,
and a listing of `/` shows each one that exists as a directory:

| Path | Volume | Writable |
| --- | --- | --- |
| `/hk` | housekeeping sample files, in flash | no |
| `/boot` | firmware slots, with `CONFIG_KFSW_FWU_FILES` | no |
| `/tmp` | `/kfsw/tmp`, RAM, with `CONFIG_KFSW_STORAGE_TMP` | yes |

`/tmp` is LittleFS on a RAM disk, formatted at every boot; nothing in it
survives a reset. The composition picks the disk with the `kfsw,tmp-disk`
chosen node: 32 KiB in the Linux composition and in SRAM2 on the NUCLEO,
16 KiB on the Pico W.

A transfer that would leave less than `CONFIG_KFSW_FTP_SPACE_MARGIN_BYTES`
(4096 by default) free on its destination volume is refused with `-ENOSPC`
before the partial file is created. When a transfer starts over, the old
partial counts as free space, because it is deleted first. The firmware upload path writes the slot
and is not checked.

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
ordering and retransmission, so FTP has no retry layer of its own; the offset
in each data message is checked so a stray or repeated packet can't advance
the write.

### Transfers

File data is sent in chunks of up to 192 bytes. The sender gives the total size
and IEEE CRC32, and the receiver checks both before it commits the file.

```text
client                              server
PUT (path, size, CRC32, resume)  ->
                                 <- PUT_READY (offset to start from)
DATA (that offset)               ->
DATA (next offset)               -> writes <path>.part
                                 <- PUT_RESULT after sync, check and rename
```

A download is the same in the other direction:

```text
client                              server
GET (path, held bytes, resume)   ->
                                 <- GET_INFO (size, CRC32, offset it starts at)
                                 <- DATA (that offset)
writes <path>.part               <- DATA (next offset)
                                 <- GET_RESULT
```

The receiving side always writes `<path>.part`, syncs it, checks it and renames
it. An existing file is left alone until the rename.

### Ranges, pacing and status (B071)

`ftp get <node> <remote> <local> [gap_ms [offset length]]` downloads a
whole file with an optional inter-block gap, or exactly `length` bytes starting
at `offset`. A range replaces the local destination with those bytes after the
same temporary-file sync, size and IEEE CRC32 checks as a whole download. Its
CRC covers the selected bytes, and DATA offsets start at zero within the range.
Ranges never resume; an interrupted range leaves a partial without a resume
note. A range outside the file is refused, with no clipping. Zero length is
valid through EOF. Arithmetic overflow and ranges over
`CONFIG_KFSW_FTP_MAX_RANGE_BYTES` are refused. The **PROVISIONAL** default
maximum is **1048576 bytes (1 MiB)**.

`ftp put <node> <local> <remote> [gap_ms] [pin]` adds the same pacing to uploads.
The sender sleeps before every DATA block, including the first; zero adds no
delay. The **PROVISIONAL** maximum gap is **250 ms**, configured by
`CONFIG_KFSW_FTP_MAX_GAP_MS` (build-time range 0..500 ms). This is an inter-block
gap, not a byte-rate guarantee: block size, storage and link delays affect the
observed rate. At the standard 192-byte block size, 250 ms limits file payload
to at most 768 bytes/s. Link/RDP retransmission traffic is additional. Pacing
applies per transfer, in both directions. A firmware
upload ends with the PIN of the node, for example
`ftp put 2 /build/zephyr.signed.bin /firmware.bin 1234`; a last argument of four
characters is always the PIN. It is checked before the slot is opened and again
before activation. An upload of any other file is refused if it carries one.

`ftp status [node] <client|server>` reads the latest transfer on that side:
request ID, active/idle, bytes done/total, average bytes/s and last negative
errno. Before the first transfer all fields are zero. Snapshots persist until
the next transfer or reboot; queries do not replace them. Active includes final
verification and commit. Resumed bytes count toward progress, but the rate counts
only bytes moved during the current attempt, averaged over that attempt's elapsed
uptime (including setup). Rate is zero until elapsed time is nonzero and freezes
at completion. Percent progress can be derived from done/total; zero-total
transfers have no meaningful percentage. Local queries do not wait for the
client mutex. A second CSP connection can query either side while the server
worker transfers data; other overlapping operations still receive busy.

The C API provides `kfsw_ftp_get_ex()` / `kfsw_ftp_put_ex()` with
`struct kfsw_ftp_options`, plus `kfsw_ftp_status_local()` and
`kfsw_ftp_status_query()`. Passing NULL options preserves the legacy wire
requests, as do the original get/put functions and shell forms without options.
Explicit options use the extended opcodes even when all values are zero.

#### Wire extensions

Version remains 1 and the 24-byte big-endian header is unchanged. Existing
opcodes 1..17, field numbers and PARAM offsets are unchanged. New opcodes:

| Number | Meaning |
| --- | --- |
| 18 | Extended GET request |
| 19 | Extended PUT request |
| 20 | Transfer status request |
| 21 | Transfer status response |

Extended GET/PUT carry 12 data bytes: BE32 gap in ms at payload offset
0, BE32 source offset at 4, BE32 range length at 8. Flag bit 0 retains resume;
new bit 1 selects a GET range. Range and resume cannot be combined. Without
range, source offset and length must both be zero. Range header offset, size
and CRC must be zero. Replies and DATA retain opcodes 9..15; range GET_INFO
carries range length, range CRC and zero offset. A firmware
upload is an extended PUT with 16 data bytes: the same 12, then the PIN as four
ASCII digits. A PUT to the firmware path without it gets status 15 (denied). A
node from v1.2.5 or earlier answers the longer request with status 1 (invalid
request), and one without opcode 19 with status 9 (unsupported).

Status requests have no path/data and all header payload fields zero; flags
select 0=client or 1=server. Responses echo the query request ID, set flag bit 0
while active, and put bytes done, total and rate B/s in the header offset,
total_size and crc32 fields respectively. The eight-byte data payload holds
BE32 transfer request ID followed by the last signed errno encoded as BE32
two's complement. The header status is the query result, separate from the
transfer's retained last error. Malformed queries receive INVALID_REQUEST.

Old clients continue using original requests on new servers; new clients use
original requests on old servers when no options are requested. An old server's
codec rejects opcodes above 17 and replies GET_RESULT/UNSUPPORTED with request
ID zero. Extended requests and status recognize that refusal and return
`-ENOTSUP`, with no retry or fallback that could silently ignore a range or
pacing constraint. Tests cover both mixed-version wire directions using the
frozen pre-B071 codec and scripted transport; they do not simulate two live CSP
routers.

### Resuming a transfer

A transfer interrupted by a lost link continues when the same file is asked
for again, in either direction.

Whichever node receives keeps `<path>.part` after an interruption instead of
deleting it, and records what it is going to become in `<path>.part.map`: a
magic, a version, the intended size and CRC32, and a CRC32 over those fields.
That is the server for an upload and the client for a download, next to the
destination file either way.

On an upload the sender already knows the size and CRC32, so they travel in the
PUT request and the server continues only when its note matches them. On a
download the receiver is the one holding a partial and the only one that knows
which file it belongs to, so the GET request carries the note's size and CRC32
together with how much is already on disk, and the sending node compares them
against the file it holds now. Any mismatch gets a zero offset in `GET_INFO`,
and the client discards its partial and starts again.

The resume point is the partial's own size, not a number from the note, because a
reset can leave the note ahead of what reached flash. The CRC32 of those bytes is
recomputed before the transfer continues, and the final check still covers the
whole file.

Chunks arrive strictly in order, so the note holds no chunk map. `PUT_READY`
and `GET_INFO` carry the offset the transfer starts from, and a request without
the resume flag discards the partial and starts at zero.

A partial for a file that is never asked for again stays on disk until that
path is transferred or deleted.

The server has one acceptor and one worker and answers `busy` to a second
connection. Client calls share one static workspace behind a mutex. Each
receive waits up to `ftp_timeout_ms` (15 s by default). `ftp generate` is
limited to 32768 bytes; transfers are limited by the 32-bit size field, free
space and the link.

## Command service

`CONFIG_KFSW_COMMAND` enables the command registry used by the shell groups
and by remote callers on CSP port 11. A command has a name, a numeric ID, up to
four typed arguments and a result.

```text
shell    status 2       finds info by name, asks node 2
ground   ID 2, port 11  found by ID
             |
   same definition, validation and handler
```

No shell command runs a registry command by name. Each is reached from its
shell group: `status`, `event`, `journal`, `hk`, `fbo sched`, `golden`,
`reboot`, `csp reboot` and `gndwdt`. A new command that operators run needs a
place in a group.

Startup validates all command sets before making any command visible.
It rejects duplicate IDs or names, missing handlers, unsupported argument
types and excessive argument counts. A failed initialization can be retried.
A concurrent initializer receives `-EBUSY`. After publication every later
attempt returns `-EALREADY` and the registry remains available. Handlers run in the caller's thread under the command mutex. Remote
requests use the command server thread; local calls use the shell or calling
thread. Handlers do not run on the CSP router thread. An invocation waits up to
`CONFIG_KFSW_COMMAND_ADMISSION_MS` (500 ms by default) for the mutex, then returns
`busy` without running its handler. The detail names the command observed in
flight when the wait expires; that command may already have finished by the
time the caller reads the reply. Handler execution time is not limited.
The CSP server still serves one request at a time, so a running remote handler
can delay accepting later requests.

`reboot`, `golden_enter` and `fbo_stop` carry `KFSW_COMMAND_FLAG_NO_WAIT`: with
the right PIN they run beside a handler that is still running, so one stuck in
the shell, a procedure or a scheduled release cannot hold them back. A handler
stuck on a remote request holds the CSP server itself, and then no remote command
is read, not even `reboot`. Health watches the server for that and resets the
node, see @ref health_command_server. A reset during a save is no worse than a power cut: the
file keeps its old content until the new one is complete.

An exclusive procedure refuses every command from elsewhere, except one with the
right PIN. That one runs and counts as interleaved.

An FBO line refused as `busy` reports a failure. A ticket remains usable
if admission was refused before the handler ran. Once the handler runs,
the server caches its result, including a `busy` result. A repeated EXECUTE
with that ticket returns the cached result.

A version 1 message has a 12-byte big-endian header: version, opcode, status,
argument count, command ID, request ID and payload size. Type-length-value
arguments follow the header. Every length is checked before use, and a message
always fits one CSP packet.

The CSP adapter supplies the actual ingress interface, source node and verified
packet-HMAC flag. Packet authentication, the source address, debug-shell access
and mission authority are separate facts. GCM radio protection does not set the
command authentication flag. `CONFIG_KFSW_CSP_HMAC_REQUIRE` applies
independently of the PIN. The command service enforces it on its
socket and [PARAM](#remote-parameters) checks it in the value callback.

### Authority for irreversible commands

Another node may do a protected action when its request carries the PIN of the
target, `CONFIG_KFSW_NODE_PIN`. The sender's node number and link do not matter,
and no node is on a list. There is no session either: every request carries it.

| Protected action | Where the PIN goes |
| --- | --- |
| `reboot`, `golden_enter`, `clock_set`, `routes_keep`, `limits_load`, `fbo_stop`, `storage_format`, `param_clear` | First argument of the command |
| Remote write of a parameter with mode letter `a` | After the libparam queue |
| Upload to `/firmware.bin` over FTP | After the options of the extended PUT |
| FWU-lite activation and Golden replacement | Payload of the request |

The PIN has four digits, `1234` by default for testing, and is fixed in the
build, which refuses `0000`. A request with no PIN, a short one or a wrong one is
refused. Local procedures and limits actions are refused even with the right PIN.
It travels in clear and has 10000 values, and wrong tries are counted but not
slowed down, so it stops mistakes and not an attacker on the link.
`KFSW_GOLDEN_UPDATE=n` locks Golden whatever the PIN.

Definitions with `KFSW_COMMAND_FLAG_IRREVERSIBLE` also need
`KFSW_COMMAND_FLAG_PIN`, and the registry refuses one without it. Their
`authority` field names the kind of action in the refusal record.

A person at the debug shell of the node needs the PIN only to reboot it or enter
Golden. Shell FWU finish, table load and revert, `csp clock set` and local
parameter writes take none; procedures and capture shells cannot run the first
three. Uploading a table file over FTP does not adopt it. The libcsp reboot
service is not bound by this composition.

The shell replaces a typed PIN with stars in its history. The PIN is still
visible on the terminal while it is typed, and in anything that records it.

#### Protected parameter writes

These are `boot_confirmed`, `boot_attempts_left`, `boot_attempts_max`,
`gndwdt_enabled`, `ground_wtd_timeout`, `limits_enabled` and
`limits_interval_ms`. The write is a normal libparam PUSH with flag `0x10` in its
second byte and the PIN as four
ASCII digits at the end of the packet, after the hardware ID if there is one.
Writes of other parameters, and all reads, keep the libparam format.

| Sender | Target | Protected write |
| --- | --- | --- |
| Sends the PIN | Checks the PIN | Applied if it is right, else answered `denied` |
| Sends no PIN | Checks the PIN | Answered `denied` |
| Sends the PIN | v1.2.5 or earlier | Nothing applied: `denied`, or no answer from a node that trusts the sender |
| Sends no PIN | v1.2.5 or earlier | Decided by the node list of the target |

#### Clock writes

A standard CMP clock request cannot carry a PIN, so a write is dropped without an
answer, counted and logged. Reads stay open. `csp clock <node> sync <pin>` sends
the time as the command `clock_set` instead. Without the PIN,
`csp clock <node> sync` still sends the CMP request, for nodes that are not K-FSW or are older.

The log names a scheduled command that takes a PIN, or that this node does not
know, without its arguments. The schedule and `limits.txt` keep the whole line,
so a PIN written there can be read by whoever can read those files.

Every authority refusal increments `28:0x1c` (`cmd_auth_refused`, read-only u32,
modulo 2^32 since boot), emits command event 4 when events are enabled, and writes
a warning log with class, command ID, node and ingress. The counter includes
non-registry checks and ticket PREPARE refusals. It is separate
from dispatch-only outcome counters. Event 4 carries command ID and node as
big-endian u16, DENIED at byte 4, class at 5 (other/reboot/activation/table =
0/1/2/3, clock writes are other), provenance flags at 6 (CSP/HMAC/shell = bits 0/1/2), then nine bytes of
the ingress name, truncated or zero padded. Non-registry operations use command
ID zero. Existing PARAM offsets are unchanged.

A handler runs to completion and returns a status and an optional short text.
Legacy requests are not deduplicated, so check the node state before sending
a command again after a lost reply.

Table 28 counts dispatch outcomes. The four counters start at zero each boot,
are not saved, and wrap modulo 2^32; they do not saturate. Only recorded
dispatch outcomes count: a call refused before dispatch, or one made before
the registry is initialised, is not counted. An outcome is classified by its
final status, whether or not a handler ran.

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
`csp reboot 2 1234 --retry`.
It is enabled in the Linux image. Both peers must support it and have working
entropy. An invocation first reserves a ticket, then executes it;
up to three PREPARE attempts reuse the same request bytes. Irreversible EXECUTE
is sent once; other EXECUTE requests may use up to three attempts. An unsupported
peer causes the call to fail. There is no fallback to the legacy protocol.

Typing the command again starts a new operation. Never automatically retry an
unknown irreversible outcome. Reconcile boot count/reset cause, running image,
FWU state and relevant device feedback before deciding on a new operation.
A request without `--retry` keeps its one-shot behaviour.

| Outcome | Meaning and operator action |
| --- | --- |
| `accepted` (7) | Reboot or golden restart was scheduled. This does not prove a new boot completed. |
| completed (`OK`, 0) | The synchronous handler completed its reported effect. FWU READY proves activation preparation, not that the image has booted. |
| `failed` (5) | The handler reported failure; inspect its detail and target state. A refusal is `denied` (3). |
| `outcome-unknown` (8) | Execution was interrupted, the ticket expired/was lost, or an irreversible reply was lost. Reconcile; do not retry automatically. |

Responses echo command ID and request ID; v2 also echoes the server ticket.
The command retry machinery has no separate boot-epoch field. Tickets are
volatile and confined to the server boot that issued them. Client results retain request ID and ticket; the shell prints them for irreversible
operations. Unknown transport outcomes also include them in their detail. Reset clears
the cache; replaying an absent EXECUTE ticket returns outcome-unknown and never
runs the handler. Durable exactly-once execution across reset is out of scope.

FWU-lite keeps its existing request ID, transfer ID and generation identity.
A stale/missing activation generation reports wire status 11 (`outcome-unknown`).
The client reports `-EINPROGRESS` on that response or a lost activation reply,
with no activation resend. Its warning log carries the request, transfer and
generation. A successful activation response means accepted preparation; check
image and boot feedback for completion. Standard FTP firmware PUT also reports
`-EINPROGRESS` if its final receipt is lost. FTP wire status 15 means that the
PIN is missing or wrong. Uploading the same image again is a new operation, not reconciliation.

The node keeps `CONFIG_KFSW_COMMAND_RETRY_SLOTS` tickets (8) for
`CONFIG_KFSW_COMMAND_RETRY_WINDOW_MS` (60000) by default. A new call gets BUSY
when all are in use. EXECUTE with an expired or unknown ticket returns
`outcome-unknown`. A restart discards every ticket.

#### Wire format

Version 2 adds an eight-byte token to the header (20 bytes total), preserving
argument encoding. Opcodes 3/4 prepare and return a ticket; opcode 5 executes
it, and opcode 2 returns the result. Prepare carries a random client nonce;
execute carries the returned random server ticket. The cache matches source
node, ticket, command ID, request ID, argument count and the entire payload.
A repeated prepare within its lifetime returns the same ticket without
extending its deadline. A repeated execute returns the recorded result. A
failed entropy read prevents allocation. Handlers run synchronously and need
their own execution bounds. Ticket lifetimes do not follow clock changes.

## Remote shell execution

`CONFIG_KFSW_REMEXEC` lets an operator read which shell commands a node offers
and run one of them, on CSP port 8, with its output coming back to the node
that asked. The Linux, NUCLEO L496 and Pico W images enable it. Capturing
output needs a second shell instance, one more thread of
`CONFIG_SHELL_STACK_SIZE`, measured on the L496 at 6924 bytes of flash and 8832
of RAM.

A command is unreachable until the composition marks it in the list handed to
`kfsw_remexec_init()`. The listing reads the same array the executor checks.
There is no wildcard, no debug mode and no PIN; a composition that marks
nothing lists nothing and refuses every execution.

### How a composition marks a command

The list lives beside the composition, in
`k-fsw/app/src/remexec/remexec_allowlist.c`, not in the service:

```c
static const struct kfsw_remexec_entry remexec_entries[] = {
	{.command = "storage info", .help = "Filesystem totals and mount state"},
};
```

`command` is the shell command as typed, with its subcommand and without
arguments. `help` is the line the listing shows. Marking a command marks its
arguments too, so mark only commands whose every argument is safe to run from
the ground. The reference list holds read-only commands that finish promptly
and print little.

`kfsw_remexec_init()` refuses a list rather than serving part of one. It
rejects more entries than `CONFIG_KFSW_REMEXEC_MAX_ENTRIES` (16), an entry
without a command or help text, a command longer than 64 bytes, a command
holding a byte that is not printable, and a repeated command. A rejected list
leaves the node offering nothing.

### What an operator sees

A refusal names the command and says it is not offered, never a generic
failure:

```text
remexec: 'storage test' is not offered for remote execution
```

The log and the parameter table keep only the first word of the refused line,
because an argument may be a PIN.

A command line is at most 64 bytes and must be printable ASCII; a longer or
malformed one is refused with its own reason. One server thread serves one
connection at a time, with a listen backlog of one, so a second request waits
for the first to finish and times out at the client if it waits too long.

### The output cap and what truncation looks like

A reply carries at most `CONFIG_KFSW_REMEXEC_OUTPUT_MAX` bytes, 200 by
default, which keeps one reply inside a single CSP buffer on the narrowest
link. The service counts every byte the command printed, keeps the first cap
bytes and reports the rest as dropped:

```text
node: 2
command: version
output: 200 of 264 bytes, truncated, 64 dropped
K-FSW: v1.1.0
...
```

The status and the truncation are reported separately: a command that returns
zero and overruns the cap reports `status: ok` with `truncated`. The listing shares the cap: a long allowlist comes back
truncated, and `remexec <node> get <command>` narrows it.

### Execution and timeout

Execution runs on the remote execution server thread, so a slow handler cannot
stall the CSP router. A shell handler runs to completion and cannot be
aborted, so `CONFIG_KFSW_REMEXEC_TIMEOUT_MS` (5000) is the budget the serving
node measures an execution against. A client waits one second longer, so a
small overrun is still reported, with the output and the return value:

```text
node: 18
command: kernel sleep 1500
output: 0 bytes
remexec: ran past its time budget and returned 0
```

Past that wait the node only seems not to answer. A handler that never returns
holds the server thread: no later request is served, and each client times
out. Only the allowlist guards against that.

If the requesting node goes away mid-execution, the command still runs to
completion. The reply is sent on the connection and discarded by the link,
nothing is queued and nothing is retried, and the serving node's counters
still record the execution. A client that timed out does not know whether the
command ran; read table 38 or the log on the next pass.

A request addressed to the local node is refused: the capture shell cannot be
driven from the shell that asked.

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
| `remexec_last_command` | The last command line asked for, with its arguments |

See @ref kfsw_services_remexec.

## Resource monitor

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

An event is raised when a sweep finds a thread at the alert threshold that was
not there in the sweep before. A thread that stays there raises no second event.
The event and the log line describe the new thread. If several are new, the
busiest comes first and each later sweep reports one more. The log line also
gives the number of threads over the threshold.

Use `resmon show` for the summary, `resmon sample` for a new sweep and
`resmon alert <percent>` to set the threshold.

### Inspect individual threads

Run `resmon threads` in the local debug shell. Follow the printed command
(`resmon threads 4`, for example) for the next four rows. Each call reads
the current list without updating sweep counters or triggering alerts.
Offsets start at zero and can shift when threads start or exit.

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

The update service checks an image as it arrives and the bootloader checks the
slot it boots. Nothing else reads the slot that is not running, or the recovery
image, ever again, so a bit flip in either is found when the image is needed
and not before. `KFSW_SCRUB` re-reads them and compares a CRC32 against a
reference that outlives a reset.

| Region | Where | Image starts at |
| --- | --- | --- |
| `slot0` | `slot0_partition` | the partition start |
| `slot1` | `slot1_partition` | the partition start for the previous image a swap left there, else `kfsw_fwu_slot_write_offset()`, one sector in, for an uploaded one |
| `golden` | the `kfsw,golden-partition` node | the partition start |

The storage partition is not a region: it changes with every ordinary write.

A region is swept only when it holds an image, meaning the bootloader's magic
at that region's image offset. The length swept comes from the image header, so
an erased tail does not change the result and an empty secondary slot reads as
`empty` rather than as a fault.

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

The reference is learned on command, never silently: a region whose reference
is unknown reports `unknown` and never `ok`. `scrub learn <region>` sweeps the
region and takes what is on flash now as the reference, then writes the
parameter snapshot, because a reference held only in RAM would be relearned at
every boot and could never report a mismatch.

A mismatch logs an error and raises an event once per crossing. So does a region
with a reference that now reads as empty or cannot be read. It re-arms when
a sweep finds the region matching again, after a new image is written and
learned.

From the shell: `scrub status`, `scrub sweep [region]` and
`scrub learn <region>`.

An update replaces what is in the slots, so a reference learned before it no
longer matches, and every boot reports the mismatch again. Once the new image
is confirmed, learn the slots that had a reference, `scrub learn slot0` and
`scrub learn slot1`.

`KFSW_SCRUB` depends on `KFSW_FWU`, because the secondary image sits where the
update service writes it. A sweep reads hundreds of kilobytes of flash, so
`KFSW_SCRUB_PERIOD_MS` defaults to 3600000 ms; the read is chunked and yields
between chunks, so it does not starve the watchdog feed. The recovery
composition leaves scrub off: it has no parameter persistence, so it could not
hold a reference.

## Limits

`KFSW_LIMITS` watches local or remote numeric parameters against a bound and releases a
command when one is crossed. The rules are one text file,
`limits/limits.txt` under the FTP root, uploaded as a procedure is and read at
boot, on `limits load [file]` and on the command `limits_load <pin> <file>`:

```text
# parameter          cmp  bound  dwell  node  action
stack_worst_used     >    90     3      0     event_stats
```

The first five whitespace separated fields are the parameter, the comparison
(`>`, `>=`, `<`, `<=`, `==`, `!=`), the bound, the dwell and the node. Everything
after them is the action, a registered command with its arguments, kept as
written. A line starting with `#` is a comment; there are no trailing comments.

A parameter may have a `<node>:` prefix, for example `12:t_x > 5 1 0 noop`.
The prefix selects where to read; the node column still selects where to release
the action. `0:` and this node's own address read locally. The prefix must be an
unsigned unicast CSP address; an empty prefix or name, a second colon and a
broadcast address are refused. A nonzero prefix needs `KFSW_PARAM_CSP`.
Remote rules load without contacting the peer and bind their type on a successful
read. A float-only bound with `==` or `!=` is refused at load.

The bound is read as the parameter's own type, so a fractional bound on an
integer parameter is refused, and `==` and `!=` are refused on a float. The
dwell is how many consecutive sweeps must satisfy the comparison, from 1 to 255.
The action must be a command from the command registry, such as `event_stats`
or `noop`, with the right arguments; shell commands are not actions. A rule may
not restart its own node. The action is checked when the file loads, not when it
fires.

A file with any bad line is refused whole. The previous rules stay in force,
`limits_parse_errors` rises, and `limits status` and `limits_error_line` name
the line and what was wrong with it.

To change the rules of a node in flight, upload the file and load it with the PIN
of that node, because a file can remove every rule:

```text
ftp put 2 /limits/night.txt /limits/night.txt
limits load 2 1234 night.txt
```

The shell sends the command `limits_load <pin> <file>`. The reply is `rules: N`, or
`line N:` and what was wrong. Without the right PIN nothing is loaded. Procedures
and rules cannot load a file on their own node, even with the PIN. The load waits
for a sweep in progress, which can take 5 seconds with remote rules, so the reply
can come later than the command timeout; the outcome is then unknown, and
`limits_rules` and `limits_error_line` say what happened. A reset loads
`CONFIG_KFSW_LIMITS_FILE` again, so upload under that name to keep the new rules.

A rule fires once per crossing. The action is released through the scheduler of
file based operations, one second out, so the release is recorded and may
address another node. The rule then latches, and re-arms on the first sweep that
finds the comparison false. A release that fails is counted in `limits_failures`
and tried again on the next sweep.

A rule waits at least `CONFIG_KFSW_LIMITS_REPEAT_S` (60 seconds by default)
between two releases, so a value that sits on its bound cannot release on every
other sweep. A crossing that lasts longer than the wait is released when the wait
ends; a shorter one releases nothing, and `limits list` shows the rule as `armed`
meanwhile. Loading a file ends every wait.

Rules are swept every `CONFIG_KFSW_LIMITS_INTERVAL_MS` (10000 ms by default).
Remote reads run on a dedicated workqueue, `CONFIG_KFSW_LIMITS_STACK_SIZE`
(2560 bytes) at `CONFIG_KFSW_LIMITS_PRIORITY` (4), below the router and
servers. Each sweep gives remote I/O half the
interval, capped at 5000 ms; manual sweeps with interval zero use 5000 ms.
Rules are grouped by node, up to 16 names per call. Each group gets its own
deadline from the time left divided by the remaining groups, with a 10 ms
minimum. Name resolution can cost an exchange per cache miss, and the descriptor
cache holds one node, so calls do not imply one wire exchange per node.
When less than 10 ms remains, the sweep logs a warning and leaves unfinished
rules for the next sweep, resuming at the first unread rule. Deferred rules keep
their streak and latch and are excluded from the shell's evaluated count.

A remote name is only looked up when it is read, so a misspelt one is not
refused at load. When the node cannot give one of the names, the group is read
again in smaller parts within the same deadline, and only the rule with that
name goes unread.

A failed remote read resets each affected streak, keeps the latch and releases
nothing. Both failure counters rise once per affected rule. `limits_failed_by`
names the last node whose read failed and clears when that node next answers or
a file loads successfully. A returned non-numeric type, float equality or a bound
that does not fit resets the streak and adds only to `limits_failures`; it never
compares. Local rules run first, so a rule watching `limits_failed_by` sees a
remote failure on the next sweep.

| Parameter | Mode | Meaning |
| --- | --- | --- |
| `limits_rules` | r | Rules in force |
| `limits_running` | r | Whether the periodic sweep is scheduled |
| `limits_enabled` | wp | 0 stops the sweeps and keeps the loaded rules |
| `limits_interval_ms` | wp | Between sweeps; 0 for none, otherwise 100 to 3600000 |
| `limits_sweeps` | r | Sweeps completed while enabled |
| `limits_fires` | r | Actions released |
| `limits_failures` | r | Parameter reads and releases that failed |
| `limits_remote_failures` | r | Remote reads that failed, counted per rule |
| `limits_failed_by` | r | Last node whose read failed; 0 on recovery or load |
| `limits_parse_errors` | r | Files refused for a bad line |
| `limits_last_fired_ms` | r | Uptime of the last release; 0 before any |
| `limits_last_fired` | r | Index of the rule that fired last; 255 before any |
| `limits_error_line` | r | Line that got the last file refused |

From the shell: `limits status`, `limits list`, `limits load [file]`,
`limits load <node> <pin> <file>` and `limits sweep`. `KFSW_LIMITS` depends on
`KFSW_PARAM` and `KFSW_FBO`.

## Watchdogs

Three watchdogs answer three different questions. Each resets the node when
its answer is no. @ref fault_recovery shows how they fit with the other fault
mechanisms.

| Watchdog | Proves | Fed by | Timeout | Enabled in |
| --- | --- | --- | --- | --- |
| Hardware | the CPU still runs | health, while every watched component reports | 8000 ms on the NUCLEO | `CONFIG_KFSW_WATCHDOG`, NUCLEO and Pico W |
| Health | the threads and the system workqueue still run | the main loop (`app`), the CSP router probe (`csp`) and the internal `sys_workq` heartbeat | 4000 ms `app`, 8000 ms `csp`, 3000 ms `sys_workq` (provisional) | `CONFIG_KFSW_HEALTH`, NUCLEO L496 and Pico W, including NUCLEO Golden; F746 Golden stays off |
| Ground | somebody still talks to the node | a ground watchdog feed over CSP | 24 h, from 2 h to 5 days | `CONFIG_KFSW_GNDWDT`, Linux, NUCLEO and Pico W |

### Hardware watchdog

The MCU's independent watchdog, IWDG on the STM32L4, runs from its own
low-speed oscillator and cannot be stopped once started. Zephyr drives it
through its watchdog driver. `main()` arms it first, before storage and the
services, so a hang anywhere in startup still ends in a reset. A keep-alive on
the system workqueue feeds it until health takes over. With startup
supervision that handover is immediately after arming, and
`kfsw_platform_watchdog_release()` does not wait: once it returns, the
keep-alive does not feed again. Without startup supervision, health takes
over when `kfsw_health_start()` runs.
native_sim has no hardware watchdog. The [NUCLEO target](../targets/index.md#watchdog) explains
why it is the independent watchdog and not `watchdog0`.

### Health

Health decides when the hardware watchdog is fed. Evaluation runs in a
preemptible thread named `health`, at `CONFIG_KFSW_HEALTH_SUPERVISOR_PRIORITY`
(default 1). It does not run on the system workqueue. Provisional priority
order, lowest number first: CSP router 0, supervisor 1, system workqueue 2,
main 3. When the queue heartbeat is on, the build requires the system
workqueue's priority number to be greater than the supervisor's.

Each watched component has a deadline. While all of them report in time,
health feeds the watchdog, and when one misses its deadline health stops
feeding and the hardware watchdog resets the board. A refused feed is
returned by `kfsw_health_evaluate()`, `feeding` goes to no, and the feed
counter counts only successful feeds. A runtime miss recovers if the
component reports again before the watchdog expires. A startup failure is
latched. `kfsw_health_startup_begin()`, `kfsw_health_startup_next()` and
`kfsw_health_start()` time the stages. A budget overrun, a failed or
unacknowledged takeover, or a missing watchdog starves the watchdog for
good. The system workqueue is the internal component `sys_workq` (health
slot 4): a short work item, period 250 ms and deadline 3000 ms. Callers
cannot report or unregister it. Stage budgets, the queue period and
deadline, the takeover limit and the priority order are provisional
implementation defaults, not measured limits. Final numbers come from
characterisation (`CONFIG_KFSW_HEALTH_TIMING`, `health timing` and
`tools/startup-supervision-timing.py`) and owner approval. Host captures
do not measure MCU flash latency or physical watchdog bounds; those need
HIL. Queue diagnosis is at most Dq + P + J and the reset at most Dq + P +
J + Tmax; stage diagnosis is at most the budget plus P + J. @ref health-guide
defines the symbols and keeps diagnosis time separate from reset time. A
board stuck with interrupts running but its threads or the system workqueue
blocked is reset this way. Health needs the hardware watchdog, so it is off
on Linux. Table 31 publishes the service and one slot per named component.
See @ref health-guide for registration, the slots, startup supervision and
reacting before the reset.

### Ground watchdog

The ground watchdog resets a node nobody has talked to for too long, so a
spacecraft that lost its way out of contact eventually starts again from a
known state. The countdown restarts only on command 16, `ground_wtd`, carrying
the exact text `KFSWWSFK`, received over CSP. Any node may send it. Ping,
telemetry, parameter traffic and local feed attempts do not count. The timeout
is 2 hours to 5 days (7200-432000 seconds), with a 24-hour default (86400
seconds). On a node with `CONFIG_KFSW_LASTWORDS` the next run reads `last_reason`
6 and the timeout in `last_detail`.

From another node's console, feed node 2 and read it back:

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

A node does not feed itself: `gndwdt feed` refuses its own address. Underneath
it is command 16, `ground_wtd`, with `KFSWWSFK` or `get`, which is what a ground
tool sends. Both nodes need `CONFIG_KFSW_GNDWDT` and
`CONFIG_KFSW_COMMAND_CSP`. The command uses port 11 by default. The magic word
guards against an accidental feed and authenticates nobody. A repeated legacy
request feeds again.
With a ticketed request, a duplicate returns the saved result without feeding
again.

#### Ground contact during procedures

Read `ground_wtd_cnt` before starting an exclusive procedure. An exclusive
claim blocks external commands, including valid feeds, while the procedure
waits. Each refused feed returns `busy` and leaves the countdown unchanged.
`fbo stop <node> <pin>` ends the procedure and lets feeds in again.
The procedure cannot renew its own countdown. A shared procedure allows a
valid remote feed. An invalid feed still fails.

Budget for every wait, command and file close plus the next ground contact.
Twelve consecutive waits of 600 seconds alone use the entire minimum
two-hour window. The countdown may already be partly spent when the claim
starts. After cancellation, wait for the claim to clear and verify the next
feed. Once expiry has latched, the feed returns `unavailable`.

#### Ground station and parameters

A ground station built with `tools/k-ground` carries the service so it can feed
others, but its own countdown starts disarmed: nobody feeds the ground. `gndwdt
on` arms it.

Table 35 exposes:

| Parameter | Mode | Meaning |
| --- | --- | --- |
| `gndwdt_enabled` | w | Whether the countdown is armed |
| `ground_wtd_timeout` | w | Timeout in seconds, 7200 to 432000; default 86400 |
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
the local countdown. Changing the timeout or re-enabling the watchdog does not
restart it. A node re-enabled after its deadline can reset at the next check.
Send a valid feed first. A reset already queued is not cancelled.

## Event record

`CONFIG_KFSW_EVENT` keeps events in a RAM ring of `CONFIG_KFSW_EVENT_RING_DEPTH`
records (32 by default). Each event has a source, an ID, a monotonic timestamp,
a sequence number, a severity and a small payload, so it can be decoded without
parsing console text.

```text
console  FTP put 2 /build/test.txt -> /uplink/test.txt: PASS
         bytes: 256
         crc32: 0ce9d363
event    source=ftp id=1 payload={node:2, bytes:256, crc32:0x0ce9d363}
```

Sequence gaps identify missing events.

There are twelve sources, numbered 1 to 12, and `kfsw_event_emit()` refuses any
other:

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
are stored as given; a producer that sends one over a link writes it
big-endian. Ordinary capacity remains `CONFIG_KFSW_EVENT_RING_DEPTH`. Reset
and lastwords each have an additional independent slot; the explicit fault and
recovery pool adds `CONFIG_KFSW_EVENT_EVIDENCE_DEPTH` slots. Exhaustion replaces
the oldest record in the same class. `events_overwritten` counts ordinary
replacements; `events_protected_lost` counts protected replacements. Counters
saturate and remain readable after `event clear`. Age reads and visits merge
all classes in sequence order. Recording takes a bounded spinlock and visits
run outside it, so emitting is safe from interrupt context.

The protected event set is boot-ready and boot-lastwords; ground watchdog
expiry; low-stack alerts; scrub mismatch; limits fired; health faults; a KISS
link that stopped sending; and
table rejected or reverted. Boot payloads are protected independently of severity. Unknown IDs,
including unrelated CRITICAL traffic, use ordinary capacity. Fault/recovery
records cannot replace either boot class. Boot evidence lives until a new
report of the same class, an explicit RAM clear, or reset. Committed journal
evidence survives routine rotation and reopen until superseded in its class.

The three `*_EVIDENCE_DEPTH` defaults of four and the one-slot reset and
lastwords reservations are **PROVISIONAL B067 sizes**. Ordinary capacities are
unchanged even at their minimum settings. This adds six event records, six
journal queue records, six journal metadata entries and six log records at the
defaults. The existing journal pending record and writer are reused. The Pico W
composition provisionally keeps eight ordinary log messages plus six evidence
slots to fit its RAM budget. Rate
limiting, repeat aggregation and console timing are outside this policy.

Read another node's events with `event stats <node>` and
`event tail <node> <age>`. The ring does not survive a reset.

## Modules

`kfsw-modules` holds the code for a specific device or subsystem, built on
these services. Each module has its own parameter table, numbered 50 to 99.

| Module | Table | What it is |
| --- | --- | --- |
| `radio-uhf` | 50 | Holybro SiK UHF radio: identity, status and optional link encryption |
| `temperature-sensor-example` | 51 | The MCU's die temperature, sampled on a work queue; the module to copy |
| `gpredict` | 52 | Pass tracking driven by Gpredict on the ground: rotator bearing and corrected frequency |
| `button-test` | 67 | A board button and three LEDs, for bench tests |

The [kfsw-modules README](https://github.com/dgonzalez97/kfsw-modules#readme)
says how a module is laid out and how to add one.
