# Persistence<!-- {#persistence} -->

<!-- [TOC] -->

On the L496, three parts of flash survive a reset. LittleFS holds settings
and files. MCUboot reads the boot budget from a separate partition before
LittleFS mounts. The bootloader and update service manage the image slots.

```mermaid
flowchart LR
    STORAGE["Storage partition"] --> LFS["LittleFS at /kfsw"]
    LFS --> DATA["Settings, files and journal"]
    BUDGET["Boot partition"] --> NVS["NVS"]
    NVS --> STATE["Boot budget and routes"]
    SLOTS["Image partitions"] --> BOOT["MCUboot"]
    BOOT --> IMAGE["Flight or Golden"]
```

## The volume

`kfsw-platform` mounts the `kfsw,storage-partition` partition at `/kfsw`
and reports its capacity. Services use the Zephyr filesystem API. The L496
runs LittleFS directly on flash. On the F746, a ZMS disk divides large
physical sectors into smaller logical sectors for LittleFS.
See `src/storage.c` and `src/storage_zms_disk.c` in `kfsw-platform`.

If a write fails, LittleFS tries another block. When no block can take the
data, the save fails and the previous file remains available.

An erased volume can be formatted automatically. A damaged volume with
data on it stays unmounted. The PIN-protected `storage_format` command
erases the volume and mounts a new one. Close all open files first.

The RAM disk at `/kfsw/tmp` starts empty on every boot.

## Small records

To save a record, `kfsw_snapshot_write()` writes a temporary file, syncs it
and renames it over the previous file. The rename is atomic. If power fails,
the reader sees either the previous record or the new one.

The parameter snapshot (`/kfsw/params/parameters.dat`), housekeeping definitions
(`/kfsw/hk`), boot trial record (`/kfsw/boot-trial.dat`), table files
(`/kfsw/ftp/tables`) and time-tagged command queue (`/kfsw/fbo-schedule.dat`)
use this pattern. The queue reads its record in chunks. The other readers
use `kfsw_snapshot_read()` in `kfsw-services/src/snapshot_file.c`.

Each record includes a magic value or version, fixed-width big-endian
fields and a trailing CRC32. The loader checks the record before applying
it. Invalid settings leave the defaults in place.

If the boot trial record fails validation, startup moves it to
`/kfsw/boot-trial.bad`, replacing any previous rejected record, and starts
a fresh `KBT1` record. `boot_trial_quarantined` counts successful renames
since startup. Open and read errors leave the file in place. If the rename
fails, startup reports the load error and marks the diagnostics invalid.

## Choosing how a parameter survives a reset

These five examples show what happens to settings and counters on the L496.

| Parameter | After a reset |
| --- | --- |
| `csp_packet_trace` | Returns to its compiled default. |
| `ground_wtd_timeout` | Returns to the mission profile. A PIN is required to change it. |
| `boot_delay_ms` | Uses the last saved value or the compiled default. |
| `boot_count` | Startup increments the saved count. This value is read-only. |
| `boot_attempts_left` | MCUboot reads the boot store and counts each flight start. |

The trace flag and watchdog timeout live in RAM. The boot delay and count
use a LittleFS snapshot. Loading an old snapshot cannot restore spent
boot attempts.

### Flight and Golden routes

`CONFIG_KFSW_CSP_ROUTE_TABLE` sets the default routes for each image.

- **Flight** saves a requested `csp_route_table` in the parameter snapshot.
  With a boot store, the first upgrade accepts a valid saved table. Later
  changes get one trial boot. Confirm the new routes with
  `csp routes keep <node> <pin>` or the next boot restores the previous
  confirmed table from the boot store.
- **Golden** always loads its own compiled routes. Its route table is
  read-only.

### Loading a snapshot

At startup, each parameter starts at its compiled default. The loader
applies valid, compatible entries from the snapshot. A manual load applies
those entries to the current RAM values. A missing entry leaves the current
value alone in both cases.

### Selecting an owner and representation

- Use RAM for telemetry and short experiments. A read-only value can come
  from a sampling callback. A live setting takes effect immediately.
- For ordinary configuration use `KFSW_PARAM_FLAG_PERSISTENT`. The current
  KPAR format accepts unsigned and hexadecimal 8, 16 and 32-bit values,
  signed 16 and 32-bit values, single-precision floats when enabled,
  terminated strings and fixed-size data. It has no encoding for signed
  8-bit values, 64-bit integers or doubles. Include the terminator in string
  capacity. Use a stable name and retain a former name across a rename.
- Set `KFSW_PARAM_FLAG_OWNER_STORE` together with the persistent flag when a
  service has to recover before the filesystem mounts or needs a fallible
  apply operation. The service must define its own reset and error handling.
  Snapshot commands never overwrite these records.

### Saving and checking a setting

`CONFIG_KFSW_PARAM_AUTOSAVE_DEFAULT` starts enabled. The saved
`param_autosave` value, when present, overrides it. An automatic write
updates just the parameters accepted in that request. Updating the restart
counter, learning a scrub reference or rolling back a route preserves other
entries, including ones from a different image. An unreadable snapshot
blocks these updates: a set still works in RAM, but `param_save_failures` goes
up and `param verify` fails. Inspect the error before replacing the file. From
another node, run `param clear <node> <pin>` and then set every value again that
differs from its default. On the node itself `param save` writes them all.

A remote reply can arrive before the save completes. Read the value back,
then run `param verify <node> <name>` to compare RAM with the validated file.
If the write is still in progress, retry verification. Check `param_saves`
and `param_save_failures` before restarting. A match for a route verifies
the staged value only. Confirm its connectivity separately on the next boot.

For manual changes, set `param_autosave` to 0 and use `param save` locally
when the entire configuration is ready. Save once to retain the disabled
setting itself. `param defaults` changes the snapshot-backed values in RAM.
`param clear` deletes the snapshot. Neither operation erases the boot store.

### Memory choices

Linux emulates flash. On the L496 with MCUboot, LittleFS and the two-page
NVS boot store occupy separate partitions. A board without a boot store
cannot offer the one-start trial guarantee. A shared ZMS partition requires
the ZMS disk layer for LittleFS.

FRAM is a future backend. Enabling it requires a Kconfig choice and a ready
device in devicetree. Keep the same read, atomic save and clear operations.
Use two slots with a generation and CRC, verify a new slot before selecting
it, and preserve the previous valid copy across a power cut. Select the
boot store independently so MCUboot and the application agree. Migration
must be explicit to avoid reviving stale settings from another medium.

## Logs and files

The journal at `/kfsw/journal.bin` stores boot reports and events at warning
severity or higher. Its writer runs in a separate thread. A power cut can
lose the newest queued record. `hk store` keeps each report's samples in a
ring of fixed-size slots under `/kfsw/hk`, overwriting the oldest first.

Use `ftp put` to upload procedures, limit rules and other files under
`/kfsw/ftp`. The radio key at `/kfsw/radio-uhf.key` is outside the FTP root.

With `CONFIG_KFSW_FWU_FILES`, the update service exposes the two image slots
as read-only files under `/kfsw/boot`. FTP reads them directly from the
image partitions.

## The boot budget

On the L496, MCUboot reads and updates the boot budget in the two-page
`kfsw-boot-budget` partition. The NVS records also hold the Golden entry
history and route state. Boot counting works even when LittleFS cannot
mount. The F746 uses the shared ZMS store. See the
[firmware update guide](https://github.com/dgonzalez97/k-fsw/blob/develop/docs/fwu/README.md)
for the image selection rules.

## What does not persist

A reset clears the event ring, log history and live housekeeping state.
The last words note survives a reset in retained RAM. It disappears when
the node loses power.
