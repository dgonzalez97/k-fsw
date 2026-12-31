# Fault detection and recovery {#fault_recovery}

[TOC]

K-FSW has no single fault service. Each mechanism watches one thing and does
one thing when it goes wrong, and most only tell the ground. The ones that act
escalate in a fixed order: report, then a command the operator wrote in
advance, then a reset, and after enough startups without a ground feed, the recovery
image. @ref services describes each one.

```mermaid
flowchart TD
    HEALTH["Health: a component missed its deadline"]
    FATAL["Fatal error handler"]
    SUPPLY["Supply detector: brownout"]
    GNDWDT["Ground watchdog: no feed in time"]
    LIMITS["Limits: a parameter crossed a bound"]
    MONITORS["Resmon and scrub: stack or image changed"]
    NOTE["Last words note in retained RAM"]
    EVENT["Event and log for the ground"]
    ACTION["Command released through FBO"]
    IWDG["Hardware watchdog reset"]
    REBOOT["Software reboot"]
    BOOT["Next boot: reset cause, note, boot attempts"]
    GOLDEN["Golden executing in place"]

    MONITORS --> EVENT
    LIMITS --> EVENT
    LIMITS --> ACTION
    HEALTH --> NOTE
    HEALTH -- "stops feeding" --> IWDG
    FATAL --> NOTE
    FATAL --> REBOOT
    SUPPLY --> NOTE
    SUPPLY -- "brownout reset" --> BOOT
    GNDWDT --> REBOOT
    IWDG --> BOOT
    REBOOT --> BOOT
    BOOT -- "no attempts left" --> GOLDEN
```

## Watching

Two monitors only report. The resource monitor (`KFSW_RESMON`) sweeps the
kernel's thread list and raises an event when a thread's stack use reaches
the alert level. The image scrub (`KFSW_SCRUB`) re-reads the image slots and
the Golden partition, compares a CRC32 against a reference the operator
learned, and raises an event when one changes. Neither changes anything on the
node. An operator reads the events, or a limit acts on the parameters they
publish.

## Acting on a value

Limits (`KFSW_LIMITS`) watch numeric parameters. A rule names a parameter, a
comparison, a bound, how many consecutive sweeps it must hold, and a command
to release. A rule that fires records a `limits` event, and the command goes
through the file based operations scheduler, so the release is logged and can
address another node. This is where a mission
writes its local recovery: switch off a load, change a mode, restart a
subsystem. The rule file is uploaded like any other file, and nothing in the
image has to change.

## Resetting

Three mechanisms reset the node, each for a different question.

Health (`KFSW_HEALTH`) asks whether the threads still run. Each watched
component has a deadline: the main loop (`app`) and a loopback ping through
the CSP router (`csp`) in the reference build. While all of them report in
time, health feeds the hardware watchdog. When one misses, health writes a
`starved` note and stops feeding, and the watchdog resets the MCU. On the
NUCLEO that is the independent watchdog with an 8 s timeout. `main()` arms
it before anything else, and health takes it over from the platform
keep-alive straight after, so every startup stage is timed against a budget.
A stage past its budget starves the watchdog for good (see the health guide,
"Startup supervision"). Health checks run in their own thread, not on the
system workqueue, and the queue itself is watched as `sys_workq`.

The ground watchdog (`KFSW_GNDWDT`) asks whether anybody still talks to the
node. Only a `ground_wtd` feed command restarts its countdown, 24 hours by
default. Any node can send it, so do not schedule feeds on another node: they
would hide the loss of the ground. At zero it reboots the node, on the assumption that a node nobody
has reached for a day has lost its way and should start again from a known
state.
The reference Golden and flight images enable it with the same compiled
default timeout. Their runtime parameters can be changed independently.
Golden also runs startup and system workqueue supervision.

A fatal error records the available fault address in the last words note
(`app/src/fatal.c`). On non-POSIX targets with `CONFIG_REBOOT`, the handler
requests a cold reboot. Other configurations halt; a watchdog reset then
requires an armed hardware watchdog.
On the NUCLEO MCUboot profile the bootloader arms the 30 s IWDG before jumping,
so a fault before `main()` still resets.

## Across a reset

The last words note is a small record in RAM that a reset does not clear. The
code that causes a reset writes why: `commanded` from a reboot command,
`starved` from health, `gndwdt` from the ground watchdog with its timeout in
seconds, `fatal` with the faulting address, `brownout` from the
supply detector where the board has one. At the next boot,
`kfsw-services/src/boot.c` reads it together with the hardware reset cause,
and table 32 shows both (`last_reason`, `last_detail`, `last_uptime_ms`,
`boot_reset_cause`). A power cut clears the RAM, so no note means either a
power loss or a reset nothing explained.

On the NUCLEO swap profile, `CONFIG_KFSW_MCUBOOT_HOOK` moves counting and
selection into MCUboot. MCUboot first completes swaps and reverts, then spends
one attempt before executing a valid primary. Every reset counts, including a
commanded reboot. With three attempts the primary runs with 2, 1, then 0 left;
the next reset executes Golden directly from its partition. An unconfirmed
trial runs even at zero so MCUboot's revert keeps precedence. An invalid primary
enters Golden immediately, including when it cannot reach application startup.

MCUboot validates Golden with its own signature and TLV validation, checks the
partition bound and reset vector, and leaves slot0 untouched. Golden stays
latched until a ground refill or FWU activation; it never confirms slot0 or
refills itself. Its startup supervision still starts. A stable flight run
refills after `CONFIG_KFSW_BOOT_BUDGET_STABLE_S`, with a healthy supervision
window when health is enabled. While the ground watchdog is armed
the refill also waits for a ground feed in the same run. Every restart without a
feed therefore counts, whatever caused it: a ground watchdog reset, a power cut, a
fault or a commanded reboot. With three attempts the fourth restart in a row
without a feed runs Golden, also on the bench. Feed the node once per start, or
disarm the ground watchdog, to refill.

| `boot_attempts_max` | Restarts without a feed until Golden | Longest time at the default 24 hours | With the `weekend` profile, 96 hours |
|---|---|---|---|
| 3 | 4 | about 4 days | about 16 days |
| 5 | 6 | about 6 days | about 24 days |
| 10 | 11 | about 11 days | about 44 days |

These times are for a full budget and a node that restarts only when the ground
watchdog expires. Any other restart makes them shorter.

A healthy node goes to Golden too when the ground is off for that long. Golden
has no housekeeping, files, procedures or limits, so the mission work stops. Feed
the node before a planned break. For a long one set `boot_attempts_max` and then
`boot_attempts_left` to the same value, because raising the maximum does not
refill. For example `param set <node> boot_attempts_max 10 <pin>` and then
`param set <node> boot_attempts_left 10 <pin>`. A
changed `ground_wtd_timeout` lasts only until the next reset. To return to the
same image, send `param set <node> boot_attempts_left 3 <pin>`, `csp reboot <node>
<pin>` and then `gndwdt feed <node>`.

Linux has no MCUboot and no
automatic consumption.

Table 32 reports `boot_golden_reason` (0 primary, 1 budget, 2 primary invalid,
255 unavailable) and `boot_golden_entries` (saturating transition count; 65535
also means unavailable). Evidence uses NVS ID 3, magic G, version 2, CRC32 and
history fallback. B007's installation guard was removed with the application
copy path. Its NVS ID 2 and parameter offset `0x3e` (`boot_golden_blocked`) are
retired and reserved; existing guard records are ignored, never migrated into
entry evidence. A blank entry history starts with zero entries and primary as
the preceding image. PROVISIONAL parameter offsets are `0x3f` for reason and
`0xb0` for entries; these do not overlap the revisions string.

A store open/read fault disables consumption and evidence writes for that boot
and lets a valid primary run with the compiled budget. Empty or damaged budget
history uses the compiled maximum; B204 still recovers the newest valid budget
record. No mount failure formats the store. A failed write is logged; durable
consumption cannot be guaranteed with faulty flash.

An invalid Golden falls back to a valid primary. If both images are invalid,
MCUboot panics and its 30 s IWDG resets it without writing the early store.
By default neither the application nor the hook writes Golden. B020 adds
`CONFIG_KFSW_GOLDEN_UPDATE` (default n): confirmed flight, with no pending swap,
may accept an explicit ground replacement that quotes the node PIN.
Golden itself cannot contain this writer. Stage in slot1 and verify the full
signature, partition bound and Golden-linked reset vector before any erase.
The FWU lock protects staging until copying completes. The header is written
last and the destination is validated again; the flight slot stays untouched.

The erase-to-header-commit interval is a non-atomic recovery window: power loss
can leave Golden invalid. The B002 hook then retains valid flight, even at zero
budget. Golden protection is lost until ground completes a fresh replacement;
a concurrent later failure of flight cannot be recovered through invalid Golden.
The hook tests cover erased Golden, partial header and rejected signature with
valid flight. Accepted/completed/failed events and since-boot attempt/outcome
parameters in table 30 expose replacement evidence; @ref firmware_update gives
the protocol and offsets.

Owner decision 2026-12-05 resolves B019 with B020: MCUboot software and hardware
downgrade prevention remain OFF. Golden update requires signature validation,
without a version or security-counter downgrade guard.
Provision the newly linked Golden before deploying this MCUboot: an old Golden
linked for slot0 is rejected by the reset-vector check. @ref firmware_update
has operator commands and the hardware acceptance contract.

The persistent journal (`KFSW_JOURNAL`) keeps boot reports and events of
warning severity and above in flash, and the trial diagnostics in `/kfsw/boot-trial.dat` count
the unconfirmed boots of the running image. A ground station reads both at
the next pass to learn what happened while nobody was listening.

A trial record that fails its checks is renamed to `/kfsw/boot-trial.bad`,
replacing the previous rejected record, before a fresh count starts. The
read-only `boot_trial_quarantined` counter reports successful quarantines since
startup. If the rename fails, the original record stays and diagnostics remain
invalid.

## What is not here

There is no central fault manager and no spacecraft mode. A mission that
needs one builds it on these pieces: the events and parameters say what is
wrong, limits and procedures act on them, and the resets are the last line.
