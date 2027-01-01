# Persistence {#persistence}

[TOC]

What a node keeps across a reset lives in three places in flash, and each has
its own owner. Most of it is files in one LittleFS volume. The boot budget is
a separate record, because it must be read before the filesystem is mounted.
The images themselves are partitions that only the bootloader and the update
service write.

```mermaid
flowchart TB
    subgraph FLASH["Flash partitions"]
        STORAGE["kfsw,storage-partition"]
        BUDGETPART["kfsw-boot-budget"]
        SLOTS["Image slots and Golden"]
    end
    ZMS["ZMS disk, coarse-sector boards only"]
    LFS["LittleFS mounted at /kfsw"]
    NVS["NVS records for the boot budget, entry evidence and routes"]
    SNAP["kfsw_snapshot_write: temporary file, sync, rename"]
    PARAMS["/kfsw/params: PARAM snapshot"]
    HKDEF["/kfsw/hk: HK report definitions"]
    TRIAL["/kfsw/boot-trial.dat"]
    TABLES["/kfsw/ftp/tables: table files"]
    SCHED["/kfsw/fbo-schedule.dat: time-tagged queue"]
    JOURNAL["/kfsw/journal.bin"]
    FTPROOT["/kfsw/ftp: uploads, procedures, limits"]
    BOOTFILES["/kfsw/boot: the slots as read-only files"]

    STORAGE --> LFS
    STORAGE -.-> ZMS
    ZMS -.-> LFS
    BUDGETPART --> NVS
    LFS --> SNAP
    SNAP --> PARAMS
    SNAP --> HKDEF
    SNAP --> TRIAL
    SNAP --> TABLES
    SNAP --> SCHED
    LFS --> JOURNAL
    LFS --> FTPROOT
    SLOTS --> BOOTFILES
```

## The volume

`kfsw-platform` owns the storage partition (`src/storage.c`). It mounts
LittleFS at `/kfsw`, refuses to format anything that is not fully erased, and
reports capacity. Every service above it uses the ordinary Zephyr filesystem
API once the volume is mounted, so a service has no idea which flash is
underneath.

A flash cell that refuses a write does not stop the node. The storage layer
reports the block to LittleFS as bad, and LittleFS writes the data to another
one. If no block takes the data, the save fails with an error and the last
saved file stays.

A volume that is damaged and not erased stays unmounted. `kfsw_storage_format()`,
behind the PIN command `storage_format`, empties the volume or repairs it, and
leaves it mounted. It refuses while a file is open.

On a board whose flash has only a few large sectors, LittleFS cannot hold a
directory tree directly. There the platform puts a ZMS disk between the
partition and LittleFS (`src/storage_zms_disk.c`): many small logical sectors
over the large physical ones. Nothing above LittleFS changes. The NUCLEO-L496ZG
does not need it; the F746 profile does. @ref services has the measurements.

A second, small volume at `/kfsw/tmp` is a RAM disk formatted at every boot,
for files that must not survive one.

## Small records

Most of what a service saves is one small record that must be either the old
version or the new one, never half of each. `kfsw_snapshot_write()`
(`kfsw-services/src/snapshot_file.c`) writes a temporary file, syncs it and
renames it over the old one. LittleFS makes the rename atomic, so a power cut
at any point leaves one complete copy.
`kfsw_snapshot_read()` in the same file reads a whole record back for all of
them except the command queue, which is read piece by piece.

Five services use it: the parameter snapshot, the HK report definitions, the
boot trial record, the table files and the time-tagged command queue
(`/kfsw/fbo-schedule.dat`). Each record has the same shape: a magic
or version, big-endian fixed-width fields, and a trailing CRC32 that the
loader checks before applying anything. A record that fails the check is
reported and the compiled defaults stay. Boot trial records are the exception:
a record that fails its checks is renamed to `/kfsw/boot-trial.bad`,
replacing the previous rejected record, followed by a fresh `KBT1` record. An
error opening or reading it moves nothing.
The read-only `boot_trial_quarantined` counter counts successful renames since
startup. If the rename fails, the original record stays and the load error is
returned with diagnostics invalid.

## Choosing how a parameter survives a reset

Start from the consequence of losing a change. The C type controls the bytes on
the wire. The flags and the owning service decide where those bytes live.

| Example | Where it lives | What restores it |
| --- | --- | --- |
| Factory route table | Constant in the image | `CONFIG_KFSW_CSP_ROUTE_TABLE` |
| `csp_packet_trace` | RAM | Compiled default on restart |
| `ground_wtd_timeout` | RAM, PIN protected | The mission profile on restart |
| `boot_delay_ms` | RAM and LittleFS | Last valid saved value, otherwise its default |
| `boot_count` | Read-only in RAM, saved by startup | The snapshot when available |
| `boot_attempts_left` | Boot store | MCUboot and the boot service |
| Flight `csp_route_table` | Pending value in RAM and LittleFS | One flight trial, confirmed routes kept separately |
| Golden `csp_route_table` | Read-only image setting | Golden's own `CONFIG_KFSW_CSP_ROUTE_TABLE` on every start |

A profile sets an initial value. Registration copies each typed default into
RAM. Loading applies only compatible, validated entries. A save never changes
the constants compiled into an image. If a node boots without its snapshot,
ordinary settings start at their defaults. A manual load overlays the current
RAM values, so a missing entry leaves the current value alone.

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

The journal (`/kfsw/journal.bin`) is a ring written by its own thread. It keeps
boot reports and events of warning severity and above, not log lines, and it accepts losing
the newest queued record in a power cut. `hk store` keeps each report's
samples in a ring file of fixed-size slots under `/kfsw/hk`, overwritten
oldest first.

Under `/kfsw/ftp` are the files an operator uploads: procedures for file based
operations, the limits rules and anything else sent with `ftp put`. The radio
module keeps its key in `/kfsw/radio-uhf.key`, outside that root, so no file
transfer can read it.

`/kfsw/boot` is not stored in LittleFS. With `CONFIG_KFSW_FWU_FILES` the update
service mounts the two image slots there as read-only files, so the ground can
read an image back with FTP.

## The boot budget

The boot budget is an NVS record in its own two-page partition
(`kfsw-platform/src/boot_store.c`), not a file. MCUboot reads and writes it
before it starts the image, so a node whose filesystem is broken still counts
its boots. On the F746 the record is in the shared ZMS
store. It is also kept out of the
parameter snapshot on purpose: restoring an old snapshot must never give back
attempts the node has already spent. @ref firmware_update explains the budget.

## What does not persist

The event ring, the log history and the live HK state are RAM. The last words
note is RAM that a reset does not clear, but a power cut does. A value that
must survive a power cut has to be written to one of the places above.
