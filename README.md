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

[Get started](https://dgonzalez97.github.io/k-fsw/main/getting_started.html) · [Try it on Linux](#kfsw-on-linux) · [Command reference](https://dgonzalez97.github.io/k-fsw/main/commands.html) · [Tested configurations](https://dgonzalez97.github.io/k-fsw/main/project_status.html) · [Webpage](https://kfsw.space/)

The [west manifest](west.yml) pins the modules, services, communications
and platform support used by the application.

![K-FSW combines modules, services, communications and platform support on Zephyr.](docs/media/layout.svg)

## What comes with KFSW

| Service | What it does · [Large print](docs/media/services.svg) |
| :--- | :--- |
| **[Firmware update (FWU)](https://dgonzalez97.github.io/k-fsw/main/firmware_update.html#:~:text=an%20update%20from%20the%20ground)** | Upload a signed image over FTP or FWU lite. On the NUCLEO-L496ZG swap profile, MCUboot rolls back an unconfirmed trial at the next reset. |
| **[Golden recovery](https://dgonzalez97.github.io/k-fsw/main/firmware_update.html)** | On the L496, Golden boots with its own routes if the primary image is invalid or a confirmed image runs out of boot attempts. |
| **[Health and watchdogs](https://dgonzalez97.github.io/k-fsw/main/health-guide.html)** | A missed deadline stops hardware watchdog feeds. The [ground watchdog](https://dgonzalez97.github.io/k-fsw/main/services.html#:~:text=ground%20watchdog) tracks a separate feed from mission control. |
| **[Parameters](https://dgonzalez97.github.io/k-fsw/main/services.html#:~:text=parameters)** | Read and change settings locally or over CSP. Save selected values and compare them with flash using `param verify`. |
| **[Commands and procedures](https://dgonzalez97.github.io/k-fsw/main/services.html#:~:text=file%20based%20operations)** | Send a command, schedule it for a pass or run a stored procedure. |
| **[Housekeeping](https://dgonzalez97.github.io/k-fsw/main/services.html#:~:text=housekeeping)** | Collect parameters in reports, store them on board and send them to the ground for decoding in Yamcs. |
| **[Events, logs and limits](https://dgonzalez97.github.io/k-fsw/main/fault_recovery.html)** | Record events and run a command when a value stays outside its limits. |
| **[File transfer](https://dgonzalez97.github.io/k-fsw/main/services.html#:~:text=file%20transfer)** | Resume interrupted transfers and verify the length and CRC32 before replacing a file. |
| **[Communications](https://dgonzalez97.github.io/k-fsw/main/communications.html)** | Route CubeSat Space Protocol (CSP) packets over CAN or UART/KISS. With the boot store enabled, try a route for one boot and confirm it from the ground. |

## Modules

A module owns a device or subsystem, its state, commands, parameters and
tests. Select it in Kconfig and describe its wiring in devicetree.

| Module | What it provides · [Large print](docs/media/modules.svg) |
| :--- | :--- |
| **[GPIO](https://github.com/dgonzalez97/kfsw-modules/tree/develop/button-test)** | Debounced input events, press counts and control of three digital outputs. |
| **[Temperature](https://github.com/dgonzalez97/kfsw-modules/tree/develop/temperature-sensor-example)** | MCU temperature, sample validity and read failure counts. |
| **[Gpredict](https://github.com/dgonzalez97/kfsw-modules/tree/develop/gpredict)** | Spacecraft profiles, pass status and antenna pointing angles. |
| **[UHF radio](https://github.com/dgonzalez97/kfsw-modules/tree/develop/radio-uhf)** | Configuration and status of a Holybro SiK radio over a serial link. |
| **GNU Radio** (proposed) | A K-FSW ground node could exchange frames with a GNU Radio flowgraph for a software-defined radio. |

You could add a **power controller** that reports bus current and switches
loads, a **payload camera** that schedules exposures and stores images, or
an **attitude sensor** that publishes measurements and validity flags.
Give the module its own parameter table and reuse the command, housekeeping
and file services.

[Module interface and examples](https://github.com/dgonzalez97/kfsw-modules) · [Application architecture](https://dgonzalez97.github.io/k-fsw/main/architecture.html)

## KFSW on Linux

[Set up the west workspace](https://dgonzalez97.github.io/k-fsw/main/getting_started.html) and run these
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

![With socat installed, run ./k-fsw/tests/csp-smoke.sh --terminal. Node 1 runs csp ping 2, csp ident 2, status 2 and param whichtables 2 over KISS. Press Ctrl-D to exit.](docs/media/two-linux-nodes.gif)

## KFSW on hardware

In this earlier bench demo, the ground node asks three boards to identify
themselves. [Choose a board or add your own](app/boards/README.md).

![Ground node identifies a NUCLEO, a Kinetis and an RP2040 across two links.](docs/media/multi-board-can.gif)

## Inspect packets in Wireshark

Use the [CSP dissectors](https://github.com/dgonzalez97/kfsw-csp-tools/blob/9cabc2f6eccc07dd5f81299daa04da2b3efbe79a/README.md#wireshark-dissector)
to inspect live or recorded CSP 2 traffic over KISS and open CSP 1 captures
from CAN or ZMQ.

![Wireshark decodes the identity reply from node 2 to node 1, with kfsw-2 visible in the payload.](docs/media/wireshark-csp2.png)

## Review telemetry in Yamcs

The [housekeeping bridge](https://dgonzalez97.github.io/k-fsw/main/ground.html#:~:text=telemetry%20in%20yamcs) forwards
reports to Yamcs. One report definition supplies both the node's sampling
order and the ground database. This replay of a Linux sample shows report
0 with five entries. Check the sequence for gaps and the flags for missing
values.

![Yamcs shows the housekeeping frame's report ID, sequence, timestamp, entry count and completeness flag.](docs/media/yamcs-housekeeping.png)

## Test your whole flight environment

| Test | What it checks · [Large print](docs/media/tests.svg) |
| :--- | :--- |
| **Unit tests** | Zephyr's Twister checks how each component handles normal inputs and faults such as interrupted flash writes. [Line, function and branch coverage on `main`](https://dgonzalez97.github.io/k-fsw/main/coverage/index.html). |
| **Integration tests** | Linux nodes exchange CSP messages to test routing, file transfers, saved settings and restarts. |
| **[Robot Framework](https://dgonzalez97.github.io/k-fsw/main/testing.html#:~:text=Robot%20Framework)** | Operator scenarios run commands and check terminal replies, counters and state changes. |
| **[Hardware in the loop (HIL)](https://dgonzalez97.github.io/k-fsw/main/testing.html#:~:text=bench%20tests)** | Tests on real boards check wiring, link timing, resets and recovery. |

Preview the stages, then run the [software suite](https://dgonzalez97.github.io/k-fsw/main/testing.html)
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

[Preview the bench plan](https://dgonzalez97.github.io/k-fsw/main/testing.html#:~:text=plan%20a%20robot%20run%20offline)
before connecting hardware. Physical cases can replace firmware or erase
settings. Verify CAN and UART/KISS in both directions on flight and Golden
and measure recovery after a real power cut on your target.

[Documentation](https://dgonzalez97.github.io/k-fsw/main/) · [Board profiles](https://dgonzalez97.github.io/k-fsw/main/targets.html) · [Tools](tools/README.md) · [Contributing](https://dgonzalez97.github.io/k-fsw/main/development.html) · [Apache 2.0](LICENSE)
