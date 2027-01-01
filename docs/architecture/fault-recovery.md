# Fault detection and recovery<!-- {#fault_recovery} -->

<!-- [TOC] -->

The response depends on the fault. The resource monitor and image scrub
report events. A limit rule can trigger a command. A missed health deadline
or an expired ground watchdog can reset the node. On the next boot, MCUboot
checks the flight image and the remaining boot attempts before choosing
between flight and Golden. See @ref services for the configuration options.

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

## Stack and image monitoring

The resource monitor (`KFSW_RESMON`) checks each thread's stack usage and
raises an event when it reaches the alert threshold. The image scrub
(`KFSW_SCRUB`) compares the CRC32 of each image slot and the Golden
partition with the reference values recorded by the operator. A mismatch
raises an event. Both monitors publish parameters that limit rules can use.

## Commands triggered by limits

A limit rule (`KFSW_LIMITS`) compares a numeric parameter with a threshold.
The rule specifies how many consecutive checks must meet the condition and
which command to run. For example, a rule can switch off a load or restart
a subsystem.

When the rule fires, K-FSW records a `limits` event. The file-based
operations scheduler logs and dispatches the command, which can target
another node. Upload a new rules file to change the response without
rebuilding the firmware.

## Causes of a reset

**Missed deadline.** Health (`KFSW_HEALTH`) runs in a dedicated thread.
In the reference flight build it checks the main loop (`app`), a loopback
ping through the CSP router (`csp`) and the system workqueue (`sys_workq`).
If a component misses its deadline, health records `starved` and stops
feeding the hardware watchdog. The watchdog then resets the MCU.

On the NUCLEO-L496ZG, `main()` arms the independent watchdog with an 8 s
timeout. Health takes over from the platform keep-alive and checks the
deadline for each startup stage. Once a stage exceeds its budget, feeding
cannot resume until reset. Golden also supervises startup and the system
workqueue. See @ref health-guide for the timing details.

**Missed ground feed.** The ground watchdog (`KFSW_GNDWDT`) reboots the
node if it receives no `ground_wtd` feed within the configured interval.
The reference flight and Golden images both default to 24 hours. Each
image can use its own timeout at runtime. Any CSP peer can send a feed.
Avoid scheduling feeds on another spacecraft node because they would mask
a loss of ground contact.

**Fatal error.** The handler in `app/src/fatal.c` saves the fault address
in the last words note when the address is available. On non-POSIX targets
with `CONFIG_REBOOT`, the handler requests a cold reboot. Other
configurations halt until an armed watchdog
or an external reset restarts the node. In the NUCLEO MCUboot profile,
the bootloader arms the independent watchdog for 30 s before starting the
application. This covers faults that occur before `main()`.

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

Even a healthy flight image can exhaust its boot attempts during a long
gap in ground contact. Golden omits housekeeping, files, procedures and
limits. Feed the node before a planned break.

For a longer break, set `boot_attempts_max` first, then set
`boot_attempts_left` to the same value. Raising the maximum alone leaves
the current count unchanged. For example, to allow ten attempts, send
`param set <node> boot_attempts_max 10 <pin>` followed by
`param set <node> boot_attempts_left 10 <pin>`. A change to
`ground_wtd_timeout` lasts only until the next reset.

To return from Golden to the existing flight image with a budget of three
attempts, send `param set <node> boot_attempts_left 3 <pin>` and
`csp reboot <node> <pin>`. Once flight starts, send `gndwdt feed <node>`.

The Linux simulator runs without MCUboot and skips automatic boot counting.

### Find out why Golden started

Read `boot_golden_reason` in table 32. A value of 1 means the budget ran
out. A value of 2 means the primary image was invalid. A value of 0 means
no cause was recorded and 255 means the reason is unavailable.

`boot_golden_entries` counts transitions from flight to Golden. Rebooting
Golden leaves the count unchanged. A blank history starts at zero and
assumes flight was running. The maximum value, 65535, also indicates an
unavailable count. The provisional offsets are `0x3f` for the reason and
`0xb0` for the count.

NVS record 3 stores the entry history with magic `G`, version 2 and CRC32.
The loader falls back to the newest valid record. The retired installation
guard's NVS ID 2 and `boot_golden_blocked` offset `0x3e` remain reserved.
The loader ignores existing guard records.

### If the boot store or an image fails

An empty budget history or one with no valid record gives the node its
compiled maximum. If MCUboot cannot open or read the store, a valid
primary can run with the compiled budget. Counting and writes stop for
that boot. A mount failure never formats the store. A failed write is
logged and can leave the previous count in flash.

If Golden fails validation, MCUboot starts a valid primary even at zero
attempts. If both images fail, MCUboot panics and the independent watchdog
resets it after 30 seconds. The boot store stays untouched.

Provision Golden at its own link address before deploying MCUboot. An
older recovery image linked for slot 0 fails the reset-vector check.
MCUboot requires a valid signature but allows a signed older version.

Only a confirmed flight build with `CONFIG_KFSW_GOLDEN_UPDATE=y` can
replace Golden. A power cut during the copy can leave Golden unusable.
Check the result in table 30 and replace a damaged image while flight
still works. See @ref firmware_update for the command sequence, preconditions
and recovery checks.

The persistent journal (`KFSW_JOURNAL`) saves boot reports and events of
warning severity or higher in flash. The trial record in
`/kfsw/boot-trial.dat` counts unconfirmed boots of the running image.
Read both at the next pass to investigate resets during a gap in contact.

A trial record that fails its checks is renamed to `/kfsw/boot-trial.bad`,
replacing the previous rejected record, before a fresh count starts. The
read-only `boot_trial_quarantined` counter reports successful quarantines since
startup. If the rename fails, the original record stays and diagnostics remain
invalid.

## Mission recovery policy

The mission defines spacecraft modes and any central fault manager.
Use events and parameters to detect faults, then apply limit rules and
procedures to change modes or recover a subsystem.
