# Fault detection and recovery<!-- {#fault_recovery} -->

## Why did the node restart?

After contact returns, read the boot report. For example, on node 2 run

```text
status 2
param get 2 last_reason
param get 2 last_detail
param get 2 boot_attempts_left
param get 2 boot_golden_reason
```

With retained RAM enabled, `last_reason` records a commanded restart (1),
brownout (2), fatal error (3), missed health deadline (4), unknown cause (5)
or expired ground watchdog (6). Compare `last_detail` with `boot_reset_cause`.
Power loss clears the RAM record.

## What triggers a reset?

- **Missed deadline.** Health stops feeding the hardware watchdog when a
  supervised component stalls. Check `health startup` and `health list`.
- **Lost contact.** The ground watchdog expects an explicit feed. The reference
  timeout is 24 hours, or 96 hours with the weekend profile. A feed from
  another spacecraft node can hide a loss of contact.
- **Fault.** A fatal error can force a reboot. Where available, the retained
  record includes the fault address.

Resource monitoring and image scrubbing report events. A configured limit
rule can also issue a command. See @ref health-guide for supervision timing.

## Which image starts?

![MCUboot starts a valid flight trial or a valid image with attempts left. Otherwise it checks Golden.](../media/recovery.svg)

On the NUCLEO-L496ZG swap profile, three attempts let flight start with
**2, 1, then 0** left. Without a refill, the next reset selects Golden.
Commanded resets count too. Stable flight refills the budget after the
configured interval. With the ground watchdog armed, that also requires a
feed during this boot. Linux runs without MCUboot.

A valid trial can start at zero. If Golden fails validation, a valid flight
image can still start. If both images fail, the bootloader watchdog resets
the board after 30 seconds.

## Return to flight

Read `boot_golden_reason` before acting.

- **1 · Budget exhausted.** Check the cause of the resets. If the flight
  image is safe and the configured maximum allows three attempts, use
  the commands below.
- **2 · Invalid flight image.** Upload a signed replacement.
- **0 or 255.** The reason was unrecorded or unavailable. Check the journal.

```text
param set 2 boot_attempts_left 3 <pin>
csp reboot 2 <pin>
```

Once flight responds, check identity and links, then send `gndwdt feed 2`.
Golden uses its compiled routes and never refills itself. Provision it before
deployment. A power cut during replacement can leave it unusable.
See @ref firmware_update for boot selection and recovery checks.
