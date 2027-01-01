# Ground station<!-- {#ground} -->

Use `k-ground` to run ground nodes on Linux. Each node file sets one role's name,
address, routes and build options.

## Roles and addresses

| Role | CSP address | Use |
| --- | --- | --- |
| `kfsw-gnd-uhf` | 16 | Opens the UHF radio for the ground network |
| `kfsw-gnd-can` | 17 | Reaches a flight node over a SocketCAN interface |
| `kfsw-beacon` | 18 | Receives beacons from a flight node |
| `kfsw-ops` | 19 | Operator shell; doesn't open the radio |
| `kfsw-rotctl` | 20 | Antenna rotator control |

The flight profile sets the route to each ground node. `nucleo-can.conf` uses
`"3 CAN,17 CAN,16 KISS,0/0 KISS"`. Nodes 3 and 17 use CAN, node 16 uses KISS,
and `0/0 KISS` is the default route.

Each node file sets:

| Variable | Meaning |
| --- | --- |
| `KFSW_ROLE` | Role name; must match the file name |
| `KFSW_CSP_NODE` | The node's own address. `tools/k-ground` refuses a ground node below 16, and accepts up to 16382 under CSP 2 and 30 under CSP 1 |
| `KFSW_CSP_ROUTES` | The route table, at most 99 characters |
| `KFSW_CSP_VERSION` | `1` builds for a CSP 1 satellite; unset or `2` otherwise. A CSP 1 node gets its own configuration file and build directory, with a `-csp1` suffix |
| `KFSW_RADIO_UHF` | `holybro` selects the radio module |
| `KFSW_EXTRA_KCONFIG`, `KFSW_EXTRA_OVERLAY` | Extra Kconfig lines and a devicetree overlay |

Make a bench variant of the UHF gateway for flight node 2.

1. Copy `nodes/kfsw-gnd-uhf.env` to `nodes/kfsw-gnd-uhf-bench.env`. Git
   ignores `*-bench.env`.
2. Set `KFSW_ROLE=kfsw-gnd-uhf-bench` and the bench routes.
3. Run `k-ground run kfsw-gnd-uhf-bench`.

`status` shows the node identity. `comms uhf status` shows the radio settings.

```text
kfsw-gnd-uhf# status
K-FSW status
Role: kfsw-gnd-uhf
Name: kfsw-gnd-uhf
CSP node: 16
board: native_sim/native/64
```

A normal Linux image keeps the `kfsw:~$` prompt and `Role: flight`.

## Environment

| Layer | Contents | Loaded by |
| --- | --- | --- |
| Workspace `.venv` | Python, west and Zephyr tools | Your shell; K-FSW scripts activate it themselves |
| `ground-station/nodes/*.env` | Role, CSP address and routes | `tools/k-ground` |
| Holybro bench file | Serial paths and radio settings of one host | Sourced before a hardware test |

From the workspace root:

```bash
. .venv/bin/activate
west topdir
west manifest --validate
command -v socat
command -v flock
```

Both `command` checks must print a path. Install missing tools with
`sudo apt install socat util-linux`. See @ref getting_started for workspace setup.

Set other directories for the current shell.

```bash
export KGROUND_STATION_DIR="$PWD/ground-station"
export KGROUND_BUILD_ROOT="$PWD/build/k-ground"
./k-fsw/tools/k-ground build kfsw-gnd-uhf
```

| Item | Location |
| --- | --- |
| Station | `KGROUND_STATION_DIR` when set, then `./ground-station` if it holds the role's node file, then `k-fsw/ground-station` |
| Build root | `KGROUND_BUILD_ROOT`, default `$KFSW_OUTPUT_ROOT/k-ground` or `build/k-ground` |
| Role build | `<role>-node-<node>`, plus `-csp1` for CSP 1, for example `build/k-ground/kfsw-gnd-uhf-node-16` |
| Generated Kconfig fragment | Same name, in `config/` under the build root |

Unchanged settings reuse the fragment without rerunning CMake. A failed write
keeps the previous file. Keep USB device paths in the bench file.

## Configuration

```text
ground-station/
|-- README.md
|-- station.env
|-- satellites.json           Gpredict proxy profiles
|-- reports/                  HK report definitions
|-- tle/tracked.txt           TLEs of the profiled spacecraft
|-- yamcs/                    Yamcs configuration (submodule)
`-- nodes/
    |-- kfsw-beacon.env
    |-- kfsw-gnd-can.env
    |-- kfsw-gnd-uhf.env
    |-- kfsw-ops.env
    `-- kfsw-rotctl.env
```

Node files are shell environment files. Start from
[kfsw-gnd-uhf.env](https://github.com/dgonzalez97/k-fsw/blob/main/ground-station/nodes/kfsw-gnd-uhf.env)
for the radio or
[kfsw-gnd-can.env](https://github.com/dgonzalez97/k-fsw/blob/main/ground-station/nodes/kfsw-gnd-can.env)
for CAN, which sets `KFSW_EXTRA_KCONFIG` and `KFSW_EXTRA_OVERLAY`.

- `KFSW_CSP_ROUTES="2 KISS"` means node 2 in either CSP version.
- `tools/k-ground` checks the value and writes it to `CONFIG_KFSW_CSP_ROUTE_TABLE`.
  The default is `0/0 KISS` from `config/profiles/k-ground.conf`.
- FWU lite and host-file reading are on by default. Send an image from `kfsw-ops`
  with `fwu_lite send <node> /absolute/host/path`. See @ref firmware_update.

Copy the reference configuration into the workspace.

```bash
./k-fsw/tools/k-ground init
```

`init [directory]` defaults to `./ground-station` and refuses an existing path.

## Running

Start the gateway and the operator shell in two terminals. Each KISS PTY stays
free for an external bridge.

```bash
./k-fsw/tools/k-ground run kfsw-gnd-uhf
```

```bash
./k-fsw/tools/k-ground run kfsw-ops
```

Add a link name to connect the two nodes locally.

```bash
./k-fsw/tools/k-ground run kfsw-gnd-uhf --link-listen uhf-ops
```

```bash
./k-fsw/tools/k-ground run kfsw-ops --link-connect uhf-ops
```

| Option | Effect |
| --- | --- |
| `--node N` | Override the node's CSP address |
| `--link-listen NAME` | Listen on `runtime/NAME.sock` under the build root and remove that socket |
| `--link-connect NAME` | Connect to that socket, waiting until it appears |
| `--no-local-link` | Leave the PTY unconnected. Rejected together with a link name |
| `-- ARGS` | Pass the rest to `zephyr.exe`, for example `--can-if=can0` |

- `NAME` has 1 to 32 characters from `[A-Za-z0-9._-]` and starts with a letter or
  digit.
- Give each node one link option. `--link` and `--peer` are rejected, and
  `KFSW_LOCAL_LINK` in a node file is ignored.
- One listener holds a name. A second one is refused.
- The next listener removes a socket left by a crash. Any other file at that path
  stops it with an error. The `.lock` file can stay.
- A disconnect or bridge failure stops the node. Restart both commands.
- Storage is in `k-ground-storage.bin` in the build directory unless `-flash=` is
  given.

Check the link from both shells.

```text
kfsw-ops# csp ping 16
CSP ping 16: success
rtt_ms: ...

kfsw-gnd-uhf# csp ping 19
CSP ping 19: success
rtt_ms: ...
```

`demo` starts and links both nodes, then opens the operator shell. `test` checks
identities, prompts and pings in both directions (`tests/k-ground-csp-smoke.sh`).

```bash
./k-fsw/tools/k-ground demo
./k-fsw/tools/k-ground test
```

## Moving a file between ground nodes

From the operator shell:

```text
kfsw-ops# ftp generate /build/test.txt 256
FTP generate /build/test.txt: PASS
bytes: 256
crc32: 0ce9d363
kfsw-ops# ftp mkdir 16 /uplink
FTP mkdir 16 /uplink: PASS
kfsw-ops# ftp put 16 /build/test.txt /uplink/test.txt
FTP put 16 /build/test.txt -> /uplink/test.txt: PASS
bytes: 256
crc32: 0ce9d363
duration_ms: 190
throughput_Bps: 1347
kfsw-ops# ftp stat 16 /uplink/test.txt
FTP stat 16 /uplink/test.txt
type: file
bytes: 256
crc32: 0ce9d363
kfsw-ops# ftp get 16 /uplink/test.txt /build/test-returned.txt
FTP get 16 /uplink/test.txt -> /build/test-returned.txt: PASS
bytes: 256
crc32: 0ce9d363
...
kfsw-ops# ftp verify /build/test.txt /build/test-returned.txt
FTP verify /build/test.txt /build/test-returned.txt: PASS
```

Matching CRCs show an unchanged file. List it from the gateway shell.

```text
kfsw-gnd-uhf# ftp ls 16 /uplink
FTP ls 16 /uplink
file        256 test.txt
entries: 1
```

Clean up with `ftp rm 16 /uplink/test.txt`, then `ftp rm 16 /uplink`. Omit the
node for local paths. `tests/k-ground-ftp-smoke.sh` automates this sequence.

## Telemetry in Yamcs

[Yamcs](https://yamcs.org/) displays and archives housekeeping samples.
Use the configuration in `ground-station/yamcs`.

![The bridge can poll a flight node or listen for beacons. Send samples to Yamcs, save a local copy or do both.](../media/ground-telemetry.svg)

To poll report 0 on node 1, substitute the serial device for your link.

```bash
./k-fsw/tools/ground/hk-bridge.py --device /dev/pts/7 --node 1 --report 0
```

![Yamcs displays the report ID, sequence and sample time from a Linux replay.](../media/yamcs-housekeeping.png)

Samples reach Yamcs on UDP port 10015.

- `--device` is a Linux node's `uart_1` PTY or the Holybro serial device.
- The default is CSP 2. Add `--csp-version 1` for a node built with
  `config/profiles/csp-v1.conf`.
- `--node` and `--source` (default 16) must differ and lie in 1..30 for CSP 1 or
  1..16382 for CSP 2. Zero and broadcast are rejected, also during replay.

### Beacons

Send a report's latest sample periodically.

```text
hk beacon 0 1 5000      # report 0, to node 1, every five seconds
hk beacon 0 1 0         # stop
```

Receive beacons without polling.

```bash
./k-fsw/tools/ground/hk-bridge.py --device /dev/pts/7 --node 1 --listen
```

- Intervals below `CONFIG_KFSW_HK_BEACON_FLOOR_MS` (5000 ms) return `-ERANGE`.
- The report must be collecting and the node's clock must be set.
- A beacon is skipped when fewer than `CONFIG_KFSW_HK_BEACON_BUFFER_RESERVE`
  CSP buffers are free. Check `hk show` and `hk_beacons_skipped` in table 33.
- Beacons use their own port, `KFSW_HK_BEACON_PORT`.
- Persistence saves beacon settings with the report.

### Store received telemetry

Add `--store` to keep every accepted sample in a SQLite file.

```bash
./k-fsw/tools/ground/hk-bridge.py --device /dev/pts/7 --node 1 --listen \
    --store passes.db \
    --definitions k-fsw/ground-station/reports/nucleo-temperature.yaml
```

Query the gaps and samples.

```bash
sudo apt install sqlite3
sqlite3 passes.db 'SELECT * FROM gap'
sqlite3 passes.db 'SELECT sequence, node_seconds, hex(frame) FROM sample WHERE report = 0'
```

- `--definitions` stores the report definition beside the samples. A changed
  definition gets a new row. Samples that do not match it are stored without one.
- Each row is one reception, duplicates included.
- `clock_set` shows whether the node knew the time. Otherwise the host stamped the
  sample.
- The `gap` view lists missing samples.

| Sequence | `gap` view |
| --- | --- |
| 65535 to 0 | One step of the 16-bit sequence, no loss |
| Samples arrive out of order | No effect. A poll returns the newest sample first |
| Goes back while time goes on | Node restart, the count starts again |
| Steps past the wrap by more samples than the elapsed time allows at one a second, for example 40000 to 0 | Node restart, the count starts again |

Samples lost across a restart are not reported.

One run can feed both `--yamcs` and `--store`. The store needs no Java or server. If
Yamcs is unreachable, the bridge reports it and keeps recording.

## Following a pass with Gpredict

[Gpredict](http://gpredict.oz9aec.net/) computes the pass. The proxy checks its
bearings and Doppler-corrected frequency before they reach the hardware.

![The proxy forwards bearing to rotctld and frequency to rigctld.](../media/ground-control.svg)

```bash
./k-fsw/tools/ground/gpredict-proxy.py --list
./k-fsw/tools/ground/gpredict-proxy.py --profile "LUR-1"
```

A command outside the profile's rules returns `RPRT -1`, which Gpredict shows as an
error.

| Upstream | Result |
| --- | --- |
| None | Commands are accepted, checked and printed. Nothing moves |
| Set but not answering | Every command is refused |
| `--rotator-upstream 127.0.0.1:4533`, `--radio-upstream 127.0.0.1:4532` | Drives the real daemons |

With real daemons, move the proxy to other ports with `--rotator-port` and
`--radio-port`.

Before a pass, refresh `ground-station/tle/tracked.txt` and import it with Gpredict's
TLE update from local files. A TLE a few weeks old puts the antenna off the
spacecraft.

### Pointing Gpredict at it

1. In `Edit > Preferences > Interfaces > Rotators` and `> Radios`, add one of
   each with host `localhost` and the proxy's ports, 4533 and 4532 by default.
2. Open a module, then `Radio Control` and `Antenna Control` from its menu.
3. Pick the satellite and the device, and press `Engage` and `Track`.

Bearings start once the spacecraft is above the horizon.

### The profiles

`ground-station/satellites.json` has profiles for LUR-1 (60506), ROADS 1 (64535)
and ROADS 2 (64549). Each sets the allowed travel and a frequency policy.

| Policy | What the radio gets |
| --- | --- |
| `follow` | What Gpredict sent. Gpredict owns the Doppler. |
| `hold` | The profile's own frequency. Gpredict keeps correcting every cycle, so this is a standing override and not a value set once. |
| `ignore` | Nothing. The rotator is unaffected. |

Select the profile that matches the satellite in Gpredict. The protocol does not
identify the spacecraft. A profile with `"enabled": false` cannot be selected.

### Running Yamcs

Yamcs needs Java 17. `./mvnw` provides Maven.

```bash
cd k-fsw/ground-station/yamcs
./mvnw yamcs:run
```

Wait for `Yamcs started`, then open the `kfsw` instance at <http://localhost:8090>.
Keep Yamcs running while recording.

Check the mission database from another terminal in `k-fsw/ground-station/yamcs`.

```bash
./scripts/check-mdb.sh
```

Expect `MDB CHECK RESULT: PASS`. The script sends a recorded frame to Yamcs and reads
the values back.

Define a report on the node. Table 51 comes from the temperature example. For a Linux
node, build with `linux-temperature.conf` first (@ref getting_started, Add a module).

```text
kfsw:~$ hk define 0 51:0x00 51:0x10 51:0x08 3:0x00 3:0x0c
kfsw:~$ csp clock set 1789066008
kfsw:~$ hk period 0 2000
kfsw:~$ hk show
```

- `define report 0: -2` means the node lacks a table or parameter in the report.
- With an unset clock, samples have a zero timestamp and the bridge uses host time.
- `hk show` prints the collections, failures, missing values and stored samples.

Start the bridge on the node's link.

```bash
./k-fsw/tools/ground/hk-bridge.py --device "$KGROUND_HOLYBRO_DEVICE" \
    --baud 57600 --node 2 --report 0 --count 8 --interval 10
```

The bridge prints each sample. `--yamcs none` prints hex frames and sends nothing.

| Yamcs page | What to check |
| --- | --- |
| Links | `hk-udp` shows `OK, receiving on 10015`; valid datagrams go up, invalid stays at zero |
| Telemetry, Packets | One packet per sample in the `nucleo_temperature` container |
| Telemetry, Parameters | `/kfsw/nucleo_temperature_temp_mcu` in degrees, marked `ACQUIRED` |
| Archive | The stored history |

`INVALID` marks a value outside its valid range, such as the reserved value of an
unreadable sensor. Check `temp_valid` and `temp_failures`.

Read the same data from the Yamcs API.

```bash
curl -s localhost:8090/api/links/kfsw/hk-udp | python3 -m json.tool
curl -s localhost:8090/api/processors/kfsw/realtime/parameters/kfsw/nucleo_temperature_temp_mcu
curl -s 'localhost:8090/api/archive/kfsw/parameters/kfsw/nucleo_temperature_temp_mcu?limit=50&order=asc'
```

If nothing arrives:

1. Look at the frames with `--yamcs none`.
2. Check that `hk show` counts collections.
3. Check Links for invalid datagrams.

### Commanding

Yamcs only records telemetry. Send `hk define`, `hk period` and `hk clear` from a
ground shell over CSP/KISS or CAN, with the node number first.

```text
kfsw-ops# hk define 2 0 51:0x00 51:0x10 3:0x00
node: 2
report 0 defines 3 values
```

### Report definitions

Generate the node command and the Yamcs XTCE database from one YAML file.

```bash
report=k-fsw/ground-station/reports/nucleo-temperature.yaml
./k-fsw/tools/ground/hk-report.py "$report" define
# hk define 0 51:0x00 51:0x10 51:0x08 3:0x00 3:0x0c

./k-fsw/tools/ground/hk-report.py "$report" xtce \
    -o k-fsw/ground-station/yamcs/src/main/yamcs/mdb/kfsw-hk.xml
```

- From the ground, put the node number after `hk define`.
- The default CSP 2 node range is 1–16382. For CSP 1 (1–30), put `--csp-version 1`
  before the file name.
- `hk-report.py check` compares the file with a node's `param listall` and finds moved
  parameters. Use `param listall <node>` from another node to find moved tables too.

### Bridge datagrams

Each sample is one UDP datagram with a 12-byte header and the node's frame.

```text
 0  u64  Unix milliseconds   the node's clock, or the host's when it is not set
 8  u32  sequence
12  ...  housekeeping frame
```

`tests/hk-yamcs-smoke.sh` compares the received bytes with the node's shell output.

## Radio

Only one process opens each physical interface. A serial bridge connects the
`kfsw-gnd-uhf` KISS PTY to the Holybro device. Other ground roles reach the gateway
over CSP.

```text
testbench/radio-uhf/
`-- holybro/
    |-- raw-peer/
    |-- raw-nucleo-smoke.sh
    `-- csp-kiss-smoke.sh
```

| Script | Test |
| --- | --- |
| `raw-nucleo-smoke.sh` | Flashes a raw test peer on the NUCLEO and exchanges numbered messages over the radio |
| `csp-kiss-smoke.sh` | Builds ground node 16 and NUCLEO node 2 at 57600 baud, bridges the ground PTY to the USB radio, and checks interfaces, routes, ping in both directions and counters |

Radio settings and the bridge command are in
`testbench/radio-uhf/holybro/README.md`.

Table 50 has the radio identity, status and encryption settings. TX power, network ID
and air rate are not writable, because the `radio-uhf` module in `kfsw-modules` doesn't
use SiK command mode.

## Day to day

Run one reader per serial device or pseudo-terminal at a time.

### A KFSW-Linux node from the host

1. Start a node with `./k-fsw/tools/kfsw-linux run`. It prints the pseudo-terminal of
   its CSP UART (`uart_1`).
2. Define a report in its shell, for example `hk define 0 3:0x00 3:0x0c`.
3. Use that pseudo-terminal from the host.

```bash
./k-fsw/tools/ground/hk-bridge.py --device /dev/pts/7 --node 1 --report 0
./k-fsw/tools/kfsw-linux csp --device /dev/pts/7 discover --nodes 1
```

The first command sends report 0 to Yamcs. The second asks node 1 for its identity. It
needs Rust and a one-time build with
`west update kfsw-csp-tools && ./k-fsw/tools/kfsw-linux csp build`.

### Ground nodes on one host

Run `k-ground run kfsw-gnd-uhf --link-listen uhf-ops` and
`k-ground run kfsw-ops --link-connect uhf-ops` in two terminals. In the
`kfsw-ops` shell, put the flight node number first, as in `param get 2 boot_image`,
`event tail 2 0`, `hk define 2 0 ...`, `ftp put 2 ...` or `csp reboot 2 <pin>`. For a
node on Golden, see @ref firmware_golden_return.

End protected commands with the PIN of the flight node (`CONFIG_KFSW_NODE_PIN` in the
flight build). Any ground node may send them on any link.

| Protected action | Command |
| --- | --- |
| Set the clock | `csp clock 2 sync <pin>` |
| Confirm an image | `param set 2 boot_confirmed 1 <pin>` |
| Refill the boot budget | `param set 2 boot_attempts_left 3 <pin>` |
| Change the ground watchdog | `param set 2 ground_wtd_timeout 86400 <pin>` |
| Switch the limits | `param set 2 limits_enabled 0 <pin>` |
| Change the limits interval | `param set 2 limits_interval_ms 5000 <pin>` |
| Replace the limits rules | `limits load 2 <pin> <file>` |
| Stop a procedure | `fbo stop 2 <pin>` |
| Upload firmware | `ftp put 2 <file> /firmware.bin <pin>` |
| Activate firmware | `fwu_lite flash 2 <pin>` |

A missing or wrong PIN prints a refusal. `csp clock 2 sync` without a PIN prints
`-116`, a timeout.

A flight node from v1.2.5 or earlier has no PIN for the clock, image confirmation, boot
budget, ground watchdog, limits settings and limits rules. Send these without a PIN from
the `kfsw-gnd-uhf` shell, because it accepts them only from node 16.

### A pass

Start Yamcs, then the proxy and the bridge. Stop the gateway first, because
`hk-bridge.py` needs the same serial device.

```bash
./k-fsw/tools/ground/gpredict-proxy.py --profile "LUR-1" \
    --rotator-port 4543 --radio-port 4542 \
    --rotator-upstream 127.0.0.1:4533 --radio-upstream 127.0.0.1:4532
./k-fsw/tools/ground/hk-bridge.py --device "$KGROUND_HOLYBRO_DEVICE" \
    --baud 57600 --node 2 --report 0
```

During the pass:

1. Feed the ground watchdog with `gndwdt feed 2`.
2. Read what happened since the last pass with `journal remote 2` and
   `event stats 2`.
3. Pull stored housekeeping and files.

## Saving and replaying HK

From `k-fsw`, capture HK samples to a new JSONL file, then replay it.

```bash
tools/kfsw-linux hk --device /dev/pts/7 --node 1 --listen --capture hk.jsonl --yamcs none
tools/kfsw-linux hk --replay hk.jsonl --yamcs 127.0.0.1:10015
```

- **Records.** Each version-1 record has the source node, host receipt time in
  milliseconds and original HK bytes.
- **Replay.** Samples go out in file order without delays, with the node's time or the
  receipt time when its clock was unset. An invalid or truncated record stops replay.
  Earlier records may already have been sent.
- **Duplicates.** Exact duplicates from one node are suppressed for up to 60 seconds,
  within a 1024-entry window. This can include an identical sample after a reset.
- **Polling.** Only matching replies count towards `--count`. An incomplete `--once`
  poll exits unsuccessfully and keeps accepted samples. Continuous polling retries after
  `--interval`.
- **Checks.** The bridge checks framing, CRCs, HK version, flags and size bounds. Keep
  the report YAML with the capture, because value widths need it.

Rotate captures between runs. Live serial access needs PySerial. Replay uses only
Python's standard library.
