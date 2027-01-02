# Shell commands<!-- {#commands} -->

## Basics

Wait for `@READY`. Start with local commands, then try the remote examples
when node 2 is connected.

| Task | Local shell | Node 2 over CSP |
| --- | --- | --- |
| Inspect uptime, storage and revisions | `status` | `status 2` |
| List parameter tables | `param whichtables` | `param whichtables 2` |
| Read a value | `param get log_level` | `param get 2 log_level` |

Use `help` to list commands and Tab to complete names. A command's `-h`
option shows required arguments in angle brackets and optional ones in
square brackets. For example, `ftp -h` shows `get <node> <remote> <local>`
and `put <node> <local> <remote>`.

The wrong number of arguments prints the usage.

```text
kfsw:~$ ftp generate
generate: wrong parameter count
generate - Create deterministic local data: generate <path> <bytes 0..32768>
```

## Commands and build options

The shell needs `CONFIG_KFSW_DEBUG_SHELL`. If a command is missing from `help`, check its
option in the build.

| Command | Build option |
| --- | --- |
| `status`, `version`, `time`, `log` | always |
| `csp`, `comms` | `CONFIG_KFSW_CSP` |
| `comms uart` | `CONFIG_KFSW_CSP_KISS_UART` |
| `comms can` | `CONFIG_KFSW_CSP_CAN` |
| `param` | `CONFIG_KFSW_PARAM`; saving needs `CONFIG_KFSW_PARAM_PERSISTENCE` |
| `table` | `CONFIG_KFSW_TABLE` |
| `storage` | `CONFIG_KFSW_STORAGE` |
| `ftp` | `CONFIG_KFSW_FTP` |
| `event` | `CONFIG_KFSW_EVENT` |
| `journal` | `CONFIG_KFSW_JOURNAL` and `CONFIG_KFSW_COMMAND` |
| `cmd` | `CONFIG_KFSW_COMMAND` |
| `reboot` | `CONFIG_KFSW_COMMAND` and `CONFIG_REBOOT` |
| `hk` | `CONFIG_KFSW_HK` |
| `fbo` | `CONFIG_KFSW_FBO` |
| `fwu` | `CONFIG_KFSW_FWU_STANDARD` |
| `fwu_lite` | `CONFIG_KFSW_FWU_LITE_CSP` |
| `golden` | `CONFIG_KFSW_GOLDEN`, or `CONFIG_KFSW_BOOT_STORE` with `CONFIG_KFSW_PARAM` |
| `watchdog` | `CONFIG_KFSW_WATCHDOG` |
| `health` | `CONFIG_KFSW_HEALTH` |
| `gndwdt` | `CONFIG_KFSW_GNDWDT` |
| `resmon` | `CONFIG_KFSW_RESMON` |
| `limits` | `CONFIG_KFSW_LIMITS` |
| `scrub` | `CONFIG_KFSW_SCRUB` |
| `remexec` | `CONFIG_KFSW_REMEXEC` |
| `comms uhf` | `CONFIG_KFSW_RADIO_UHF_SHELL` |
| `temp` | `CONFIG_KFSW_TEMP_EXAMPLE_SHELL` |
| `gpio` | `CONFIG_KFSW_GPIO_CTRL_SHELL` |
| `button_test`, `test` | `CONFIG_KFSW_BUTTON_TEST_SHELL` |

## Two registries

Type shell commands at a terminal. Use registered commands from the ground, procedures and
limits.

| | Shell command | Registered command |
| --- | --- | --- |
| Listed by | `help` | `cmd list` |
| Defined as | Zephyr `SHELL_CMD_REGISTER` group | Command service entry with a name and numeric ID |
| Input and output | Text | Up to four typed arguments and a typed result |
| Reached from | A terminal | The callers below |
| Present with | `CONFIG_SHELL`. The golden recovery profile builds without it to save a quarter of the image | `CONFIG_KFSW_COMMAND` |

The registry holds `CONFIG_KFSW_COMMAND_MAX_COMMANDS` entries, 32 by default. More
definitions fail startup with `-ENOSPC`.

| Caller | Names the command |
| --- | --- |
| The ground, on CSP port 11 | by ID |
| A shell group | by name, through `kfsw_shell_run_command()` |
| File procedures and the time-tagged queue | by name, read from the file |
| Limits, when a parameter crosses a bound | by name, from the limit |
| The ground watchdog, on another node | by name |

With `CONFIG_KFSW_EVENT`, every dispatch records a `COMMAND_INVOKED`, `COMMAND_UNKNOWN` or
`COMMAND_REJECTED` event with the command ID, source node and status. Table 28 counts them in
`cmd_invoked`, `cmd_failed`, `cmd_unknown` and `cmd_rejected`. The counters start at zero at
each boot and wrap at 2^32.

`cmd` lists the registry and runs nothing.

| Command | Prints |
| --- | --- |
| `cmd list` | Every command this node carries, with its ID and flags |
| `cmd describe` | The same, with each argument type and the help |
| `cmd show <name>` | One command |

## Identity and time

| Command | Prints |
| --- | --- |
| `status [node]` | Role, name, CSP node, board, hardware ID, uptime, and the revision of each repository |
| `version` | K-FSW version, repository revisions, Zephyr version, board, SoC, hardware ID and the boot trial counters |
| `time` | Milliseconds and microseconds since boot |

```text
kfsw:~$ status
K-FSW status
Role: flight
Name: kfsw
CSP node: 1
board: native_sim/native/64
unit: 007f0101
uptime_ms: 10
revisions:
  k-fsw: 3516c1a1
  kfsw-platform: 049b7289
  kfsw-services: ed838173
  kfsw-comms: b4289702
  kfsw-modules: ad39ef41
  kfsw-libcsp: d62491f5
  kfsw-libparam: c8a7c104
```

- A trailing `+` on a revision marks uncommitted changes at build time.
- `status 2` shows uptime, storage state and revisions of node 2.
- Wall time is in `csp clock`.

## Logging

| Command | Arguments | Meaning |
| --- | --- | --- |
| `log test` | none | One message at each level compiled into the image |
| `log level` | `[<module> [0..4]]` | Show or set the level of each module |
| `log history` | `[before]` | Recent retained messages, or the ones before that sequence, with sequence, uptime, module, level and truncation |
| `log remote` | `<node> [count] [min level]` | Another node's newest messages, text or dictionary |
| `journal remote` | `<node> [count]` | Another node's newest journal records, in one read |

- `log history` needs `CONFIG_KFSW_LOG_HISTORY` and prints 32 messages at a time.
  `log history 67` prints the ones before message 67.
- `CONFIG_KFSW_LOG_HISTORY_DEPTH` is 32 by default, 96 on the L496 and 16 in the golden
  profiles.
- The `log_level` and `log_levels` parameters set the same filters as `log level`.
- `log_remote_format` on the serving node picks text (0) or dictionary (1). Decode
  `pkg=00000000:<hex> crc32=<hex>` lines with `tools/ground/log-decode.py --elf`.

See @ref logging.

## UHF radio

```text
kfsw-gnd-uhf# comms uhf status
UHF radio
enabled: yes
implementation: holybro-sik
expected hardware: RFD SiK 2.0 on HM-TRP
configuration source: build-time expectation, not hardware readback
expected serial: 57600 8N1
expected flow control: none
hardware status: unavailable
RF link: unknown
```

These are build settings. Check traffic and errors with `comms uart info` and
`csp interfaces`. With `CONFIG_KFSW_RADIO_UHF_CRYPTO`, `comms uhf connect` starts new
encrypted sessions with the partner node (`CONFIG_KFSW_RADIO_UHF_CRYPTO_PARTNER`).

## Named GPIO and the button example

`gpio list` shows each configured name, direction and logical state.
Read USER with `gpio button`. Turn on LD1 with `gpio green on` and turn
it off with `param set gpio_green 0`. Outputs accept `on`, `off`, `1`
or `0` in the shell. PARAM takes 0 or 1. Writes take effect immediately
and reset to the overlay defaults on boot.

The NUCLEO example also accepts the original commands.

| Command | Arguments | Meaning |
| --- | --- | --- |
| `button_test status` | none | Press count, last press and LED states |
| `test led` | `<colour> <state>` | Set green, blue or red to `on` or `off` |

```text
kfsw:~$ button_test status
press_count: 0
last_press_s: 0
led_green: off
led_blue: off
led_red: off
debounce_ms: 30
```

Holding the button counts one press. Counts reset at boot. `temp status` prints the
temperature example's cached die temperature and read counters.

## CSP

| Command | Arguments | Meaning |
| --- | --- | --- |
| `csp info` | none | Local address, identity, revision, libcsp tag, CSP protocol version and free buffers |
| `csp ident` | `[node]` | Hostname, model, revision and clock |
| `csp interfaces` | none | Interfaces with addresses and packet, error and drop counters |
| `csp ifstat` | `<node> <interface>` | Remote interface packet/byte/error counters |
| `csp routes` | none | Active static routes |
| `csp routes keep [node] <pin>` | PIN | Confirm the active flight trial |
| `csp ping` | `[node]` | Ping with CRC32 and a one-second timeout; this node without one |
| `csp counters` | `[clear]` | libcsp error counters; see @ref communications |
| `csp debug` | `[on\|off]` | Log every packet in and out |
| `csp rdp` | `[0..2]` | RDP trace detail |
| `csp clock` | `[set <utc>]` or `<node> [sync [pin]]` | Read or set wall time; another K-FSW node takes this one's time only with its PIN |
| `csp reboot` | `<node> <pin> [--retry]` | Restart a node |

```text
kfsw:~$ csp routes
0/0 -> KISS direct
kfsw:~$ csp ping 2
0/0 -> KISS direct
CSP ping 2: success
rtt_ms: ...
```

The first line of a ping is a matching route. Turn on the packet trace to see the actual link
in `VIA`. The trace affects only this node and also lands in `log history`.

```text
kfsw:~$ csp debug on
CSP packet trace: on
kfsw:~$ csp ping 2
[INFO] OUT: S 33, D 2, Dp 1, Sp 17, Pr 2, Fl 0x01, Sz 10 VIA: CAN (2), Tms 51060
[INFO] INP: S 2, D 33, Dp 17, Sp 1, Pr 2, Fl 0x01, Sz 14 VIA: CAN, Tms 51120
CSP ping 2: success
rtt_ms: 60.000
```

With several links, `csp routes` shows the interface and next hop of each static route. A
single-node prefix is `/5` in CSP 1 and `/14` in CSP 2.

```text
kfsw:~$ csp routes
10/14 -> KISS_1 direct
11/14 -> KISS_2 via 11
```

A saved `csp_route_table` replaces the built-in routes at the next boot. With a boot store it
is on trial for that start. Test the links, then confirm it with
`csp routes keep [node] <pin>`. Golden keeps its own compiled routes.

If a ping goes unanswered, check:

1. The peer address and `csp routes`.
2. Link counters with `csp interfaces`.
3. UART errors with `comms uart info`.
4. `free_buffers` with `csp info`.

### Restarting a node

`csp reboot <node> <pin>` restarts another node. `reboot <pin>` restarts this
one.

```text
kfsw:~$ csp reboot 2 4321
request: 4 ticket: 0000000000000000
reboot: denied, wrong pin

kfsw:~$ csp reboot 2 1234
request: 5 ticket: 0000000000000000
node: 2
outcome: accepted
rebooting in 500 ms
```

The ticket is zero unless the command ends in `--retry`.

- `CONFIG_KFSW_NODE_PIN` sets the four-digit PIN in the build. The default `1234` is for
  testing. The build refuses `0000`.
- The PIN cannot be read or changed at run time. `0007` doesn't match `7`.
- Any node with the PIN may restart this one.
- **The PIN travels in clear text.** Anyone listening on the link can learn it. The shell
  history shows stars in its place.

Table 32 shows why the previous run ended, on a node with `CONFIG_KFSW_LASTWORDS` (the
NUCLEO-L496ZG and the Pico W).

```text
kfsw:~$ param table 2 32
32  0x30  last_reason      u8   r  1          commanded
32  0x34  last_detail      x32  r  0x00000000 the faulting address, for a fault
32  0x38  last_uptime_ms   u32  r  5427214
```

All three at zero means power loss or an early reset. Check the hardware reset cause too.

## Links: `comms`

| Command | Arguments | Meaning |
| --- | --- | --- |
| `comms uart info` | none | Each CSP UART with baud, state, KISS name, address, CSP/KISS counters and link-test counters |
| `comms uart test` | `[interface]` | Exchange one private KISS link-test frame. An omitted name selects the only UART |
| `comms can info` | none | The CSP CAN interface: bitrate, address and counters |
| `comms can test` | `<node>` | Ping a remote unicast node with a 64-byte payload. CAN must be the sole outgoing link. The reply can use another link |
| `comms uhf status` | none | See UHF radio, above |

The link test is disabled by default. Enable `CONFIG_KFSW_CSP_UART_LINK_TEST=y`
with `CONFIG_UART_INTERRUPT_DRIVEN=y` on both endpoints, using polling RX or the
whole-frame IRQ transport. The legacy interrupt RX transport does not support it
(`-ENOTSUP`).

`comms uart test KISS_1` names the interface and looks up no CSP route:

| Result | Meaning |
| --- | --- |
| PASS | One exchange in both directions at the reported nominal baud |
| `BAUD_MISMATCH` | The two configurations disagree |
| `NO_RESPONSE` | Silence, cause `undetermined` |
| `RX_CORRUPT` | Corrupt receive, baud mismatch only `suspected` |
| `SELF_ECHO` | The request was looped back |

On a hosted PTY the line includes `evidence=software` and
`baud_verification=configured-only`. Use `csp ping` to check CSP reachability. On the NUCLEO,
type the command on the ST-LINK console. The frames leave on USART3.

## Parameters

| Command | Arguments | Meaning |
| --- | --- | --- |
| `param whichtables` | `[node]` | The tables a node carries, without values |
| `param table` | `[node] <id>` | The parameters of one table, with values |
| `param listall` | `[node]` | Every parameter of a node, with values |
| `param get` | `[node] <name>` | Read a value |
| `param set` | `[node] <name> <value>` | Write a value |
| `param describe` | `[table]` | What each parameter is, with its unit |

```text
kfsw:~$ param whichtables
 id  layer    name          params  kept  holds
---  -------  ------------  ------  ----  -----
  1  core     board             11     0  Node identity and what the board carries
  2  core     system             2     2  Boot delay, report period
  3  core     telemetry          5     0  Uptime, storage and CSP buffers
  4  core     csp               17     1  CSP counters and the route table
  5  core     storage            4     0  Filesystem size, free space, mount
 25  service  log                8     3  Log levels, colour and counters
```

- `kept` counts the values that go into the saved snapshot. It appears in local output with
  persistence enabled.
- For an older remote node, names come from this build by table ID. An unknown table is named
  `-`.

```text
kfsw:~$ param listall
table       addr  name                              type    mode  value
----------  ----  --------------------------------  ------  ----  -----
board       0x00  board_node_id                     u16     r     1
system      0x00  boot_delay_ms                     u16     wpb   0
system      0x02  app_report_ms                     u16     wp    1000
telemetry   0x00  tm_uptime_s                       u32     r     0
log         0x00  log_level                         u8      wp    1
```

| Mode letter | Meaning |
| --- | --- |
| `r` | Read-only |
| `w` | Writable |
| `p` | Saved in the snapshot |
| `b` | Applied at the next boot |
| `a` | Remote writes need the PIN of the node |

Values out of range for the parameter's type are rejected.

Turn on `echo_enabled` for Tab completion and command history. It is off by default, and
Zephyr ignores Tab and the arrow keys while echo is off.

```text
kfsw:~$ param set echo_enabled 1
kfsw:~$ status          <- repeated by the shell
K-FSW status
```

### Remote nodes

Put the decimal node number first. This needs `CONFIG_KFSW_PARAM_CSP`.

```text
kfsw:~$ param get 2 log_level
2:log_level = 1
kfsw:~$ param set 2 log_level 2
2:log_level = 2
kfsw:~$ param table 2 25
```

Remote value listings show the table number. `param whichtables <node>` gives the
names.

A refused write keeps the old value.

```text
kfsw:~$ param set 2 log_level 9
param set: node 2 refused the value '9'
```

Parameters with mode letter `a` need the PIN of the node after the value.

```text
kfsw:~$ param set 2 boot_confirmed 1
param set: boot_confirmed is protected; end the line with the pin of node 2
kfsw:~$ param set 2 boot_confirmed 1 4321
param set: node 2 refused write (wrong pin)
kfsw:~$ param set 2 boot_confirmed 1 1234
2:boot_confirmed = 1
```

Check the remote log for the reason. Older firmware may not reply to a rejected write, and
the ground station then prints `did not answer`.

### Saving

| Command | Effect |
| --- | --- |
| `param save` | Write the shared snapshot |
| `param verify [node] <name>` | Compare RAM with a fresh read of the saved value |
| `param persist <table>` | Write the entire snapshot and show that table's share |
| `param load` | Apply the saved snapshot |
| `param defaults` | Reset snapshot values to their defaults in RAM only |
| `param clear [<node> <pin>]` | Delete the snapshot and leave RAM unchanged, here or on another node |

These commands leave the boot attempt budget alone. With `param_autosave` on, changing a
snapshot value triggers a save. A failed save keeps the new value only in RAM. Check
`param get param_save_failures` and the log. See @ref services.

## Storage

| Command | Arguments | Meaning |
| --- | --- | --- |
| `storage info` | none | Filesystem, backend, mount point, state, total and free bytes |
| `storage format` | `<node> <pin>` | Delete every file of a node, or repair a filesystem that does not mount |
| `storage test` | none | Create, write, read, overwrite and delete a test file |
| `storage test write` | `<value>` | Write the persistence test value |
| `storage test read` | `<value>` | Read and compare the persistence test value |

```text
kfsw:~$ storage info
K-FSW storage
filesystem: LittleFS
backend: flash-controller@0
mount_point: /kfsw
ready: yes
total_bytes: 262144
free_bytes: 237568
tmp_mount_point: /kfsw/tmp
tmp_ready: yes
tmp_total_bytes: 32768
tmp_free_bytes: 31744
```

`storage test` writes to flash. The `tmp_` lines are the RAM volume, formatted at every boot.

**`storage format <node> <pin>` deletes every file.**

- Stop open files, transfers and HK storing first. Otherwise it is refused as busy.
- Values in RAM, the boot store, the firmware slots and Golden are not touched.
- On a node whose storage did not mount at boot, restart it afterwards.

## File transfer

Paths are rooted at `/kfsw/ftp` on the node. They start with `/` and can't contain `..` or
empty components.

| Command | Arguments | Meaning |
| --- | --- | --- |
| `ftp ls` | `[node] [directory]` | List a directory |
| `ftp stat` | `[node] <path>` | Kind, size and CRC |
| `ftp mkdir` | `[node] <directory>` | Create a directory |
| `ftp rm` | `[node] <path>` | Remove a file or empty directory |
| `ftp put` | `<node> <local> <remote> [gap_ms]` | Upload a file |
| `ftp get` | `<node> <remote> <local> [gap_ms [offset length]]` | Download a file, or a range of it |
| `ftp status` | `[node] <client\|server>` | Progress, rate and last error of a transfer |
| `ftp generate` | `<path> <bytes>` | Create a test file of up to 32768 bytes |
| `ftp verify` | `<first> <second>` | Compare two local files |

```text
kfsw:~$ ftp generate /build/sample.bin 1024
kfsw:~$ ftp mkdir 2 /exchange
kfsw:~$ ftp put 2 /build/sample.bin /exchange/sample.bin
kfsw:~$ ftp stat 2 /exchange/sample.bin
kfsw:~$ ftp get 2 /exchange/sample.bin /build/returned.bin
kfsw:~$ ftp verify /build/sample.bin /build/returned.bin
```

- Without a node, `ls`, `stat`, `mkdir` and `rm` act on this node. `put` and `get` need
  another node.
- `not enough free space` means the transfer would leave less than
  `CONFIG_KFSW_FTP_SPACE_MARGIN_BYTES` (4096) free.
- `ftp rm` refuses directories with entries, read-only paths and the storage root. A missing
  path reports `not found`.

Listing `/` also shows these directories when they exist.

| Directory | Holds | Writable |
| --- | --- | --- |
| `boot` | firmware slots, see @ref firmware_update | no |
| `hk` | housekeeping sample files | no |
| `tmp` | RAM, empty after every boot: 32 KB on Linux and the NUCLEO, 16 KB on the Pico W | yes |

Each entry starts with its kind:

| Kind | Meaning |
| --- | --- |
| `dir` | directory |
| `file` | file |
| `img` | firmware image, in `/boot` |
| `hk` | housekeeping samples, in `/hk` |
| `proc` | procedure, in `/procedures` |

```text
kfsw:~$ ftp ls /
FTP ls 1 /
dir           0 build
dir           0 limits
dir           0 procedures
dir           0 boot
dir           0 tmp
entries: 5
```

## Another node

Put the node first, as in `status 2`, `event stats 2`, `journal tail 2 0`,
`hk period 2 0 1000`, `csp reboot 2 <pin>` and `gndwdt feed 2`.

```text
kfsw:~$ status 2
node: 2
uptime_ms: 4140
storage: ready
free_bytes: 12288
revisions:
  k-fsw: 3516c1a1
  ...
```

- Remote commands need `CONFIG_KFSW_COMMAND_CSP` and use CSP port 11.
- Both nodes need the same command IDs.
- A node gets `cmd_timeout_ms` (3000 by default) to answer. No answer logs a warning.
- A request that changes the node can end in `--retry`, as in `csp reboot 2 1234 --retry`.
  See Scripts below.
- With `CONFIG_KFSW_CSP_HMAC_REQUIRE`, commands need a valid payload tag. The tag does not
  cover the source address.

The PIN of the node is required for reboot, Golden entry, firmware upload and activation,
protected parameters, the limits rules, the clock, stopping a procedure, keeping a route
trial, formatting storage and clearing the saved parameters. See @ref services.

### Identifiers

These numbers go over the link, so nodes must agree on them. Never reuse one.

Pick new numbers from the repository's band in `kfsw-services/include/kfsw/services/ids.h`.
`tools/ci/ids.py` fails on a duplicate or a number outside the band. Core means `k-fsw`,
`kfsw-platform` and `kfsw-comms`.

| Kind | Core | Services | Modules |
| --- | --- | --- | --- |
| Parameter table | 1 to 24 | 25 to 49 | 50 to 99 |
| Command | 1 to 15 | 16 to 39 | 40 to 99 |
| Event source | 50 to 99 | 1 to 49 | 100 to 199 |

The command and event source bands are provisional. Health faults use event source `health`
(12). Before ICD version 2 they used `app` (4) with the same event ID.

Append new log modules to `enum kfsw_log_module` in `log.h`, up to 32.

**Command IDs.** Composition commands are in `app/src/commands/command_definitions.c`.

| ID | Command | Defined in |
| --- | --- | --- |
| 1 to 3 | `noop`, `info`, `reboot` | `k-fsw` composition |
| 4, 5 | `event_stats`, `event_tail` | `k-fsw` composition |
| 6 to 8 | `hk_define`, `hk_period`, `hk_clear` | `k-fsw` composition |
| 9 to 13 | `journal_stats`, `journal_tail`, `journal_time`, `journal_admission`, `journal_retention` | `k-fsw` composition |
| 14, 15 | `clock_set`, `routes_keep` | `k-fsw` composition |
| 16 | `ground_wtd` | `kfsw-services`, `gndwdt.h` |
| 17 to 19 | free | |
| 20 to 23 | `fbo_run`, `fbo_sched_add`, `fbo_sched_cancel`, `fbo_sched_clear` | `kfsw-services`, `fbo.h` |
| 24 | `golden_enter` | `kfsw-services`, `golden.h`; registered by the composition |
| 25 | `limits_load` | `kfsw-services`, `limits.h` |
| 26 | `fbo_stop` | `kfsw-services`, `fbo.h` |
| 27 to 29 | `storage_format`, `param_clear`, `param_verify` | `kfsw-services`, `storage_commands.h` |
| 40 to 43 | `gpredict_select`, `gpredict_enable`, `gpredict_park`, `gpredict_clear` | `kfsw-modules`, `gpredict.h` |
| 64 | `temp_clear` | `kfsw-modules`, `temperature_sensor_example.h` |

**CSP ports.** K-FSW uses 0 management (CMP), 1 ping, 8 remote shell execution, 9 file
transfer, 10 parameter values, 11 commands, 12 parameter descriptors, 13 FWU lite, 14
housekeeping, 15 housekeeping beacons on the receiving node, and 16 log history. See
@ref communications.

**Parameter tables.** `param whichtables` lists what a node carries.

| Band | Tables |
| --- | --- |
| Core, 1 to 24 | 1 `board`, 2 `system`, 3 `telemetry`, 4 `csp`, 5 `storage`, 6 `watchdog` |
| Services, 25 to 49 | 25 `log` through 40 `limits` |
| Modules, 50 to 99 | 50 `radio-uhf`, 51 `temp_example`, 52 `gpredict`, 67 `button` |

**Node addresses.** Flight nodes use 1 to 15 and ground roles start at 16. A node outside the
range is refused, for example `Node must be 1..30: 31`.

| Version | Nodes | Broadcast |
| --- | --- | --- |
| CSP 2, the default | 1 to 16382 | 16383 |
| CSP 1 | 1 to 30 | 31 |

### Running another node's shell commands: `remexec`

`remexec` runs an allowlisted shell line on another node and returns its text. It uses CSP
port 8 and needs `CONFIG_KFSW_REMEXEC`, set in the Linux, NUCLEO-L496ZG and Pico W images.

| Command | Meaning |
| --- | --- |
| `remexec <node> get` | The commands that node offers, one a line |
| `remexec <node> get <command>` | That command and its subcommands, with their help |
| `remexec <node> run "command args"` | Run it there and print what it produced |

```text
kfsw-ops# remexec 1 get
node: 1
time
version
storage info
resmon show
event stats

kfsw-ops# remexec 1 get storage
node: 1
storage info             Filesystem totals and mount state

kfsw-ops# remexec 1 run time
node: 1
command: time
output: 36 bytes
monotonic_ms: 4140
monotonic_us: 4140210
status: ok
```

A command outside the serving node's allowlist is refused.

```text
kfsw-ops# remexec 1 run storage test
node: 1
command: storage test
remexec: 'storage test' is not offered for remote execution
```

The allowlist is in `app/src/remexec/remexec_allowlist.c`. An entry allows every argument, so
add only commands that are safe with any argument. @ref services has the limits.

Long output is truncated.

```text
output: 200 of 264 bytes, truncated, 64 dropped
```

A node cannot target itself. `remexec_refused` and `remexec_refusal` in table 38 show what a
node refused and why.

## Events

| Command | Meaning |
| --- | --- |
| `event list` | Held records, oldest first |
| `event stats [node]` | Held, capacity, recorded, overwritten and rejected counts |
| `event tail [node] <age>` | One record by age, newest is 0 |
| `event clear` | Discard held records; counters are kept |

```text
kfsw:~$ event list
     SEQ    TIME_MS SOURCE   SEVERITY    ID PAYLOAD
       0          0 boot     info         1 0000000800
Events listed: 1
```

A gap in `SEQ` means records were overwritten. Payload layouts are in the producer's header.
Events are lost at reset.

```text
kfsw:~$ event tail 2 0
node: 2
seq: 8
t_ms: 8120
src: ftp
id: 1
sev: 0
data: 0002000001000ce9d363
```

## Housekeeping

| Command | Arguments | Meaning |
| --- | --- | --- |
| `hk define` | `[node] <report> [class=N] <[node:]table:offset> ... [--retry]` | Set what a report collects |
| `hk clear` | `[node] <report> [--retry]` | Delete a report |
| `hk show` | none | Reports and counters |
| `hk collect` | `<report>` | Collect now |
| `hk get` | `<report> [count]` | Print collected samples |
| `hk period` | `[node] <report> <ms> [--retry]` | Collect periodically, 0 to stop |
| `hk store` | `<report> <ms>` | Also write samples to a file, 0 to stop |
| `hk store_clear` | `<report>` | Stop storing and delete the file |
| `hk stored` | `<report> [from=] [to=] [since=] [until=] [skip=]` | Print stored samples |
| `hk extract` | `<report> <path> [from=] [to=] [since=] [until=] [skip=]` | Copy stored samples to a file |
| `hk beacon` | `<report> <node> <ms>` | Send the latest sample periodically, 0 to stop |
| `hk save` | none | Save the report settings |

For example, `hk define 2 0 3:0 3:8` makes node 2 collect its uptime and free storage as report
0. `--retry` needs a destination node. See @ref ground for Yamcs and the ground bridge.

## File based operations

| Command | Arguments | Meaning |
| --- | --- | --- |
| `fbo run` | `<name>` | Run a procedure file |
| `fbo stop` | none, or `<node> <pin>` | Stop the running procedure |
| `fbo status` | none | Procedure, current line and counters |
| `fbo sched add` | `<+s\|@utc> <node> "<command>"` | Release a command later |
| `fbo sched cancel` | `<index>` | Cancel a scheduled entry |
| `fbo sched clear` | none | Remove all entries except those already running |
| `fbo sched list` | none | Every queued entry with its state |
| `fbo sched status` | none | Queue counters and the next deadline |

If a reply is lost, check `fbo sched list` and the target state before adding the command
again. A repeated add returns `repeated=yes` while the matching entry is `scheduled` or
`running`.

## Firmware update

| Command | Arguments | Meaning |
| --- | --- | --- |
| `fwu status` | none | State, slot geometry and checksums |
| `fwu begin` | `<size> <crc32>` | Start a transfer by hand |
| `fwu finish` | none | Verify the image and offer it to the bootloader |
| `fwu abort` | none | Abandon a transfer and erase the slot |
| `fwu_lite send` | `<node> <path>` | Upload an image to a node, or resume an upload |
| `fwu_lite status` | `[node]` | Progress here, or of an upload this node owns |
| `fwu_lite validate` | `<node>` | Have the node read back and check the stored bytes |
| `fwu_lite flash` | `<node> [pin]` | Activate a validated image; leave the PIN out only for a node from v1.2.5 or earlier |
| `fwu_lite golden` | `<node> [pin]` | Replace the Golden image with the validated one, on a node built with `CONFIG_KFSW_GOLDEN_UPDATE` |
| `fwu_lite abort` | `<node>` | Erase this sender's transfer |
| `golden status` | none | Whether the golden partition holds an image |
| `golden enter` | `[node] <pin>` | Enter recovery in place and restart; a hosted ground node sends it to another node |
| `golden attempts` | `[count]` | Read or set the startups left before recovery |

Repeat an interrupted `fwu_lite send` to resume it. Check link counters if many blocks are
resent.

After a transfer, check `swap_scheduled` in `fwu status`. If it is not set, MCUboot boots the
old image. @ref firmware_update has the procedures.

## Recovery image

```text
golden status              whether the golden partition holds an image
golden enter [node] <pin>  enter it in place and restart
golden attempts [count]    startups left before recovery, or set the budget
```

`enter` sets the budget to zero and reboots. The flight image stays in slot0. See
@ref fault_recovery for what spends an attempt.

## Watchdog and health

@ref services, under Watchdogs, lists what feeds each one.

```text
gndwdt show [node]                 ground watchdog countdown, here or on a node
gndwdt feed <node>                 feed another node's ground watchdog
gndwdt on | off                    arm or disarm the local countdown
gndwdt timeout <seconds>           silence allowed before a reset
```

```text
watchdog status                    configuration and activity
watchdog feed                      feed once
watchdog starve confirm            stop feeding; the board resets
health status                      whether the watchdog is being fed
health list                        watched components and deadlines
health startup                     startup phase, stage, budget and failure
health timing                      timing samples; needs CONFIG_KFSW_HEALTH_TIMING
health report <handle>             report a component as alive
health watch <name> <ms> confirm   watch a component that never reports
health block-workqueue confirm     block the system workqueue; the board resets
```

The `watchdog` commands need `CONFIG_KFSW_WATCHDOG` and a `kfsw,watchdog` devicetree
property. The state is `unconfigured`, `configured`, `running` or `starved`.

**`watchdog starve confirm` can't be undone.** The board resets within one timeout.
`health watch` also ends in a reset once the deadline passes. The next boot marker shows the
cause.

```text
@BOOT sw=v1.0.1 board=nucleo_l496zg/stm32l496xx unit=203037324d46500c0010001f reset=0x00000011 reset_rc=0 reset_cause=watchdog
```

Several causes can be latched at once. Here the raw mask `0x11` is the reset pin and the
watchdog.

## Scripts

1. Wait for `@READY`.
2. Send one command and wait for the prompt before sending the next.
3. Use the C APIs or the CSP services for a stable output format.

Remote requests are not retried by default. With `CONFIG_KFSW_COMMAND_RETRY`, end a request in
`--retry` to resend it without running it twice. **After a timeout, check the node's state
before sending the command again.** It may have run with only the reply lost.
