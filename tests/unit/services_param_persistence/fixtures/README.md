# v1.2.3 snapshot fixture

`v1_2_3_snapshot.h` holds a parameter snapshot written by release v1.2.3's own
`kfsw_param_persist_save()`. The suite loads it into the current schema to pin
the KPAR v1 best-effort loading rules across releases (B034). The loading rules
are unchanged: an entry that cannot be read keeps its current RAM value.

| Item | Value |
| --- | --- |
| Bytes | 383 |
| SHA256 | `96f3496bf31c255e50140832e4c4d4f7cc45df138d77a58913f45009a7ccd91b` |
| Writer | `v1_2_3_writer.c` |
| Board | `native_sim/native/64`, Zephyr v4.4.0 |
| Captured | 2026-12-04, twice from two independent builds; identical bytes |

## Source identities (v1.2.3 `west.yml`)

| Repository | Revision |
| --- | --- |
| k-fsw | `v1.2.3` (`1e8d7950cc`) |
| kfsw-platform | `2f325925a476794878676ea69b118d778887d16f` |
| kfsw-services | `1b1f7f347de5337fcfea95594a3829e926d57fbb` |
| kfsw-comms | `014906138af85edbc2b77e73c18bdbc3ba61f617` |
| kfsw-modules | `c91fd955cedfebda33339a59152d617205b4d897` |
| libcsp | `651acbfdd98188ebff373e8007bd3ddddfa34607` |
| zephyr | `v4.4.0` |

Configuration: the v1.2.3 `tests/unit/services_param_persistence/prj.conf`
unchanged (storage, LittleFS, PARAM with persistence, no CSP).

## Recapturing

1. Make a workspace with each repository above checked out at its revision
   (for example `git worktree add --detach <dir>/<repo> <revision>`), next to
   the shared `zephyr` and `modules`.
2. Copy `v1_2_3_writer.c` over that workspace's
   `k-fsw/tests/unit/services_param_persistence/src/main.c`.
3. Configure with `ZEPHYR_MODULES` set to the third-party modules only
   (`modules/fs/littlefs`, `modules/crypto/mbedtls`, `modules/hal/cmsis_6`, ...),
   so the current kfsw repositories are not picked up as modules:
   `cmake -GNinja -S <suite> -B <build> -DBOARD=native_sim/native/64 -DZEPHYR_MODULES=...`
4. `ninja -C <build>` and run `<build>/zephyr/zephyr.exe`. It prints the file
   as `@FIXTURE` hex lines. Build and run twice; the bytes must match.
5. Regenerate `v1_2_3_snapshot.h` from the hex and update the size and hash
   here and in the test.

The writer turns autosave off before setting anything, so the file is the one
explicit save. Because of that the snapshot also carries `param_autosave = 0`.

## Outcomes (table 23 "migration", old schema to current)

| Entry | Old | Current | Outcome |
| --- | --- | --- | --- |
| `m_same` | U32 | U32, same offset | Restored (1001); owner notified |
| `m_moved` | U32 at 0x04 | U32 at 0x50 | Restored by name (1002) |
| `m_removed` | U32 | absent | Not in the registry |
| `m_old_name` | U32 | renamed `m_new_name` | Old name ignored; `m_new_name` keeps RAM |
| `m_signed` | U32 | I32 | Keeps RAM; owner not notified |
| `m_validated` | U32 = 50 | U32, validator accepts at most 10 | Keeps RAM |
| `m_unpersisted` | persistent | not persistent | Keeps RAM |
| `m_owner` | persistent | persistent + owner store | Keeps RAM |
| `m_read_only` | persistent | persistent + read-only | Restored (1012) |
| `m_hex` | U32 | X32 | Restored bits (`0xDEADBEEF`) |
| `m_data` | DATA[4] | DATA[6] | Keeps RAM bytes |
| `m_str_fit` | STRING[16] "short" | STRING[8] | Restored ("short" fits) |
| `m_str_long` | STRING[16] "much-too-long" | STRING[8] | Keeps RAM |
| `m_added` | absent | U32 | Keeps RAM |

Inherited entries restored from the release tables: `test_u32` (777),
`test_i32` (-7), `test_hex` (`0xA5A5A5A5`), `log_level` (4, applied to the
logger) and `param_autosave` (0). `test_float` and `log_levels` are in the file
at their release defaults.

Each outcome is checked twice: once over compiled defaults and once over RAM
sentinels, so a kept value is distinguishable from a reset. The file on disk
is compared with the fixture before and after each load.
