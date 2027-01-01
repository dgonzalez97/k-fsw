<p align="center">
  <a href="https://kfsw.space/"><img src="docs/media/k-fsw.svg" width="327" alt="K-FSW"></a>
</p>

# Modular flight software for satellites

[![Software CI](https://github.com/dgonzalez97/k-fsw/actions/workflows/ci.yml/badge.svg?branch=develop)](https://github.com/dgonzalez97/k-fsw/actions/workflows/ci.yml?query=branch%3Adevelop)
[![Release manifest](https://github.com/dgonzalez97/k-fsw/actions/workflows/release-manifest.yml/badge.svg?branch=develop)](https://github.com/dgonzalez97/k-fsw/actions/workflows/release-manifest.yml?query=branch%3Adevelop)
[![Documentation Pages](https://github.com/dgonzalez97/k-fsw/actions/workflows/pages.yml/badge.svg?branch=develop)](https://github.com/dgonzalez97/k-fsw/actions/workflows/pages.yml?query=branch%3Adevelop)

**K-FSW is a Zephyr application for flight computers, spacecraft subsystems
and ground stations.** Choose the services each node needs, then add the
modules for your hardware. The same code runs on Linux, so you can send
commands, collect telemetry and rehearse recovery before the first board arrives.

[Get started](docs/getting-started/index.md) · [Try it on Linux](#kfsw-on-linux) · [Command reference](docs/commands/index.md) · [Tested configurations](docs/status/index.md) · [Interactive demo](https://kfsw.space/)

## Services

| Service | What it does |
| --- | --- |
| [Firmware update (FWU)](docs/fwu/README.md) | Stage a signed image over FTP or write blocks directly to flash with FWU lite. Check the image before requesting a trial boot. |
| [Health and watchdogs](docs/services/health-guide.md) | Supervise startup and component deadlines, identify a stalled component and let the hardware watchdog reset the node. |
| [Parameters](docs/services/index.md#parameters) | Read and change settings locally or over CSP. Validate writes, save selected values and check them against flash with `param verify`. |
| [Commands and procedures](docs/services/index.md#file-based-operations) | Run a command from the ground, schedule it for a pass or execute a stored procedure. |
| [Housekeeping](docs/services/index.md#housekeeping) | Sample groups of parameters together, store reports and send them to the ground for decoding in Yamcs. |
| [Events, logs and limits](docs/architecture/fault-recovery.md) | Record what happened and trigger a mission-defined command when a value stays outside its limits. |
| [File transfer](docs/services/index.md#file-transfer) | Upload, download and resume transfers. Check the length and CRC32 before replacing a file. |
| [Communications](docs/communications/index.md) | Route CubeSat Space Protocol (CSP) packets over CAN and UART/KISS. With the boot store enabled, try a route change for one boot and confirm it from the ground. |

### Firmware updates and Golden recovery

On the **NUCLEO-L496ZG** swap profile, MCUboot keeps the previous flight
image while the new one runs on trial. Check the node's identity, links and
health, then confirm the update. A reset before confirmation rolls the
update back.

If the primary image is invalid or a confirmed image has no boot attempts
left, MCUboot can start **Golden** from its own partition. Golden uses the
routes compiled into that image. A flight route change cannot redirect the
recovery link. From Golden, operators can refill the boot budget or upload
a replacement flight image.

[Follow an update from the ground](docs/fwu/README.md#an-update-from-the-ground) · [Check recovery routes](docs/communications/index.md#golden-recovery-routes)

### Health and loss of contact

A quiet link and a stalled receiver look the same to the ground. On a
supervised node, health checks whether the receiver is still making progress.
If a watched component misses its deadline, health records the fault and
stops feeding the hardware watchdog. A separate ground watchdog tracks how
long the node has gone without a feed from the ground.

On builds with health enabled, use `health list` to see component deadlines,
`health status` to check watchdog feeding and `health startup` to inspect
the startup stage. The default Linux image leaves health off. The
[Linux fault test](tests/kiss-rx-stall-smoke.sh) builds a dedicated image,
keeps the link quiet, then suspends the receiver and checks for a watchdog
reset.

## Modules

A module owns a device or subsystem, its state, commands, parameters and
tests. Select it in Kconfig and describe its wiring in devicetree. The
[west manifest](west.yml) pins the modules, services, communications and
platform support used by the application.

![K-FSW combines modules, services, communications and platform support on Zephyr.](docs/media/layout.svg)

| Available module | What it provides |
| --- | --- |
| [UHF radio](https://github.com/dgonzalez97/kfsw-modules/tree/develop/radio-uhf) | Holybro SiK radio configuration and status over a serial link |
| [Gpredict](https://github.com/dgonzalez97/kfsw-modules/tree/develop/gpredict) | Spacecraft profiles, pass state and antenna pointing angles |
| [Buttons and LEDs](https://github.com/dgonzalez97/kfsw-modules/tree/develop/button-test) | Button press counters and commands to control board LEDs |

You could add a **power controller** that reports bus current and switches
loads, a **payload camera** that schedules exposures and stores images, or
an **attitude sensor** that publishes measurements and validity flags.
Give the module its own parameter table and reuse the command, housekeeping
and file services.

[Module interface and examples](https://github.com/dgonzalez97/kfsw-modules) · [Application architecture](docs/architecture/index.md)

## KFSW on Linux

[Set up the west workspace](docs/getting-started/index.md) and run these
commands from the directory containing `k-fsw/`. Start a flight node with
temporary flash.

```bash
./k-fsw/tools/kfsw-linux build
./k-fsw/tools/kfsw-linux run -flash_in_ram
```

Look for `@SERVICES ok failures=0` and `@READY`. At the prompt, try
`status`, `csp routes` and `fwu status`. Press Ctrl-C to stop the node.
Omit `-flash_in_ram` to keep simulated flash between runs.

### Talk to a second node

With `socat` installed, start two Linux nodes connected by a local KISS
link. This command builds the test images and opens node 1's terminal.

```bash
./k-fsw/tests/csp-smoke.sh --terminal
```

After `KFSW CSP TERMINAL: READY`, ask node 2 to identify itself.

```text
csp ping 2
csp ident 2
status 2
param whichtables 2
```

`csp ident 2` shows the node address, hostname, model and firmware revision.
It requests the clock separately. The identity reply has limited space for
the revision. Use `status 2` for uptime, storage state and individual
repository revisions. Press Ctrl-D to close the two-node session.

### Inspect packets in Wireshark

The [CSP 2 dissector](https://github.com/dgonzalez97/kfsw-csp-tools/blob/9cabc2f6eccc07dd5f81299daa04da2b3efbe79a/README.md#wireshark-dissector)
decodes captures from `csp-kiss dump`. In this Linux capture, packets 1–2
are the ping, 3–4 identify node 2 and 5–6 read its clock. Select packet 4
to see the source and destination ports and the hostname in the reply.

![Wireshark decodes the identity reply from node 2 to node 1, with kfsw-2 visible in the payload.](docs/media/wireshark-csp2.png)

### Review telemetry in Yamcs

The [housekeeping bridge](docs/ground/index.md#telemetry-in-yamcs) forwards
reports to Yamcs. One report definition supplies both the node's sampling
order and the ground database. This replay of a Linux sample shows report
0 with five entries. Check the sequence for gaps and the flags for missing
values.

![Yamcs shows the housekeeping frame's report ID, sequence, timestamp, entry count and completeness flag.](docs/media/yamcs-housekeeping.png)

## Test your whole flight environment

| Test | What it checks |
| --- | --- |
| Unit tests | Zephyr's Twister runs individual components against normal inputs and failures such as interrupted flash writes. |
| Integration tests | Linux nodes exchange real CSP messages and exercise routing, file transfers, saved settings and restarts. |
| [Robot Framework](tests/README.md#robot-framework) | Repeatable operator scenarios drive terminals and check replies, counters and state changes across a sequence of commands. |
| [Hardware in the loop (HIL)](docs/testing/index.md#bench-tests) | Bench scenarios run against actual boards, probes and links to check wiring, timing, resets and recovery. |

Preview the stages, then run the [software suite](docs/testing/index.md)
from the workspace root. Neither command accesses a board.

```bash
./k-fsw/tools/ci/all.sh --plan
./k-fsw/tools/ci/all.sh --suite software
```

[Software CI on GitHub](https://github.com/dgonzalez97/k-fsw/actions/workflows/ci.yml)
builds Linux and NUCLEO-L496ZG, runs software tests and checks code quality,
memory use and undefined behavior. In [this run](https://github.com/dgonzalez97/k-fsw/actions/runs/53186108332),
all 63 software scenarios passed across 14 Robot suites. The report uses
the suite name `Hil` for both software and physical scenarios. This run
excluded physical tests.

![Robot Framework results for all 14 software suites, with 63 passes, zero failures and zero skips.](docs/media/robot-software-suites.png)

[Preview the bench plan](docs/testing/index.md#plan-a-robot-run-offline)
before connecting hardware. Physical cases can replace firmware or erase
settings. Verify CAN and UART/KISS in both directions on flight and Golden
and measure recovery after a real power cut on your target.

[Documentation](https://dgonzalez97.github.io/k-fsw/) · [Board profiles](docs/targets/index.md) · [Contributing](docs/development/index.md) · [Apache 2.0](LICENSE)
