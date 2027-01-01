# Persistence<!-- {#persistence} -->

The NUCLEO-L496ZG stores settings, boot records and firmware in separate flash partitions.

```mermaid
flowchart LR
    STORAGE["Storage partition"] --> LFS["LittleFS at /kfsw"]
    LFS --> DATA["Settings, files and journal"]
    BUDGET["Boot partition"] --> NVS["NVS"]
    NVS --> STATE["Boot budget and routes"]
    SLOTS["Image partitions"] --> BOOT["MCUboot"]
    BOOT --> IMAGE["Flight or Golden"]
```

MCUboot reads the boot budget before LittleFS mounts.

## The volume

`kfsw-platform` mounts the `kfsw,storage-partition` partition at `/kfsw`. Run
`storage info` to check it.

- **L496** runs LittleFS directly on flash.
- **F746** uses a ZMS disk to divide large physical sectors into smaller
  logical sectors for LittleFS.

See `src/storage.c` and `src/storage_zms_disk.c` in `kfsw-platform`.

| Condition | Result |
| --- | --- |
| A write fails | LittleFS tries another block |
| No block can take the data | The save fails and the previous file remains available |
| The volume is erased | It can be formatted automatically |
| The volume is damaged and holds data | It stays unmounted |

The PIN-protected `storage_format` command erases the volume and mounts a
new one. Close all open files first.

The RAM disk at `/kfsw/tmp` starts empty on every boot.

## Small records

`kfsw_snapshot_write()` writes a temporary file, syncs it and atomically
renames it over the previous file. After a power cut the reader sees either
the previous record or the new one.

| Record | Path |
| --- | --- |
| Parameter snapshot | `/kfsw/params/parameters.dat` |
| Housekeeping definitions | `/kfsw/hk` |
| Boot trial record | `/kfsw/boot-trial.dat` |
| Table files | `/kfsw/ftp/tables` |
| Time-tagged command queue | `/kfsw/fbo-schedule.dat` |

Each record has a magic value or version, fixed-width big-endian fields and
a trailing CRC32. The loader checks it before applying anything. Invalid
settings leave the defaults in place.

An invalid boot trial record moves to `/kfsw/boot-trial.bad`, replacing any
earlier one, and startup begins a fresh `KBT1` record.
`boot_trial_quarantined` counts these moves since startup. After an open, read
or rename error the file stays in place. A failed rename also marks the
diagnostics invalid.

## Choosing how a parameter survives a reset

These five examples show how the NUCLEO-L496ZG handles different settings and counters.

| Parameter | After a reset |
| --- | --- |
| `csp_packet_trace` | Returns to its compiled default. |
| `ground_wtd_timeout` | Returns to the mission profile. A PIN is required to change it. |
| `boot_delay_ms` | Uses the last saved value or the compiled default. |
| `boot_count` | Startup increments the saved count. This value is read-only. |
| `boot_attempts_left` | MCUboot reads the boot store and counts each flight start. |

Loading an old snapshot cannot restore spent boot attempts.

### Flight and Golden routes

`CONFIG_KFSW_CSP_ROUTE_TABLE` sets the default routes for each image.

- **Flight** saves a requested `csp_route_table` in the parameter snapshot.
  With a boot store, the first upgrade accepts a valid saved table. Later
  changes get one trial boot. Confirm with `csp routes keep <node> <pin>`,
  or the next boot restores the previous confirmed table from the boot store.
- **Golden** always loads its own compiled routes. Its route table is
  read-only.

### Loading a snapshot

| Load | Valid, compatible entry | Missing entry |
| --- | --- | --- |
| Startup | Replaces the compiled default | Compiled default stays |
| Manual | Replaces the current RAM value | Current RAM value stays |

### Selecting an owner and representation

| Need | Use |
| --- | --- |
| Telemetry or a short experiment | RAM. A read-only value can come from a sampling callback. A live setting takes effect immediately. |
| Ordinary configuration | `KFSW_PARAM_FLAG_PERSISTENT` |
| Recovery before the filesystem mounts, or a fallible apply | `KFSW_PARAM_FLAG_OWNER_STORE` together with the persistent flag |

KPAR accepts these types.

- Unsigned and hexadecimal 8, 16 and 32-bit values
- Signed 16 and 32-bit values
- Single-precision floats when enabled
- Terminated strings and fixed-size data

KPAR has no encoding for signed 8-bit values, 64-bit integers or doubles.
Include the terminator in string capacity. Keep the former name after a rename.

An owner-store service defines its own reset and error handling. Snapshot
commands never overwrite its records.

### Saving and checking a setting

Autosave is on by default (`CONFIG_KFSW_PARAM_AUTOSAVE_DEFAULT`). A saved
`param_autosave` value overrides it. An automatic write updates only the
parameters accepted in that request and keeps every other entry.

To check a remote save:

1. Read the value back. The reply can arrive before the save completes.
2. Run `param verify <node> <name>` to compare RAM with the validated file.
   Retry if the write is still in progress.
3. Check `param_saves` and `param_save_failures` before restarting.

A match for a route verifies the staged value only. Check the link on the next
boot.

If `param_save_failures` rises and `param verify` fails, the snapshot may be
unreadable. Sets still work in RAM. Inspect the error, then replace the file.

- **From another node**, run `param clear <node> <pin>`, then set every value
  again that differs from its default.
- **On the node**, `param save` writes them all.

To save by hand, set `param_autosave` to 0 and run `param save` locally when the
configuration is ready. That save also keeps autosave off. `param defaults`
changes the snapshot-backed values in RAM and `param clear` deletes the
snapshot. Neither erases the boot store.

### Memory choices

| Target | Storage |
| --- | --- |
| Linux | Emulated flash |
| L496 with MCUboot | LittleFS and the two-page NVS boot store in separate partitions |
| Board without a boot store | No one-start trial guarantee |
| Shared ZMS partition | LittleFS requires the ZMS disk layer |

## Logs and files

| Data | Location | Behavior |
| --- | --- | --- |
| Journal | `/kfsw/journal.bin` | Boot reports and events at warning severity or higher |
| `hk store` samples | `/kfsw/hk` | One ring of fixed-size slots per report, oldest overwritten first |
| Procedures, limit rules, other uploads | `/kfsw/ftp` | Uploaded with `ftp put` |
| Radio key | `/kfsw/radio-uhf.key` | Outside the FTP root |
| Image slots, with `CONFIG_KFSW_FWU_FILES` | `/kfsw/boot` | Read-only, read by FTP directly from the image partitions |

A power cut can lose the newest queued journal record.

## The boot budget

On the L496, MCUboot keeps the boot budget in the two-page `kfsw-boot-budget`
partition, with the Golden entry history and route state. Boot counting works
even when LittleFS cannot mount. The F746 uses the shared ZMS store. See the
[firmware update guide](https://github.com/dgonzalez97/k-fsw/blob/develop/docs/fwu/README.md)
for the image selection rules.

## What does not persist

| Data | Reset | Power loss |
| --- | --- | --- |
| Event ring, log history, live housekeeping state | Cleared | Cleared |
| Last words note in retained RAM | Survives | Cleared |
