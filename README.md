<p align="center"><img src="docs/media/title.svg" alt="K-FSW"></p>

# K-FSW (KFSW): modular flight software on Zephyr, for small satellites

[![Software CI](https://github.com/dgonzalez97/k-fsw/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/dgonzalez97/k-fsw/actions/workflows/ci.yml)
[![Documentation](https://img.shields.io/badge/docs-K--FSW-294c69)](https://dgonzalez97.github.io/k-fsw/)

K-FSW is a modular Zephyr application for CubeSats and other small
spacecraft. A team can try commands, parameters, housekeeping and firmware
updates on a Linux host before wiring a board. Each target selects its
services, devices and communication links through Kconfig and devicetree.

The 2.0 reference targets are **Linux simulation** and **NUCLEO-L496ZG**.
Start with a local console. Add a CAN or UART/KISS link, then check the
node address, routing table and resource margins against the mission design.
The [status page](docs/status/index.md) separates recorded bench evidence
from work that still needs a board.

[Documentation](https://dgonzalez97.github.io/k-fsw/) |
[Getting started](docs/getting-started/index.md) |
[Shell commands](docs/commands/index.md) |
[Project status](docs/status/index.md)

## First run without a board

[Create a west workspace](docs/getting-started/index.md) and apply the Zephyr
patches. Run the following from the directory containing `k-fsw/` and `.west/`.

```bash
./k-fsw/tools/kfsw-linux build
./k-fsw/tools/kfsw-linux run
```

Look for `@SERVICES ok failures=0` and `@READY`. At the prompt, try `status`,
`param whichtables` and `csp routes`. If startup reports `degraded`, check the
preceding errors before using the node.

| Task | Where to start |
| --- | --- |
| Choose a board or feature | [Targets](docs/targets/index.md) and [Kconfig menus](docs/zephyr/index.md) |
| Try a feature in a separate build | `./k-fsw/tools/build.sh linux --profile linux-temperature` |
| Run one test suite | `./k-fsw/tools/ci/unit.sh -s kfsw.app.startup.staged` |
| Connect two local nodes | [Linux demo](#kfsw-on-linux) |
| Check a service or command | [Services](docs/services/index.md) and [shell reference](docs/commands/index.md) |

## Repository layout

![K-FSW repositories](docs/media/layout.svg)

| Repository | Contents |
| --- | --- |
| [`k-fsw`](https://github.com/dgonzalez97/k-fsw) | Application, targets, tools, integration tests, docs |
| [`kfsw-modules`](https://github.com/dgonzalez97/kfsw-modules) | Device and subsystem modules |
| [`kfsw-services`](https://github.com/dgonzalez97/kfsw-services) | Logging, parameters, persistence, files, events, commands, health, firmware update |
| [`kfsw-comms`](https://github.com/dgonzalez97/kfsw-comms) | CSP, routing, UART/KISS and CAN transports |
| [`kfsw-platform`](https://github.com/dgonzalez97/kfsw-platform) | Zephyr mechanisms: time, storage, reset cause, watchdog, I/O |

## Modules

A module defines one device or subsystem: its interface, state, parameters,
and tests. The parameter core does not need to change.

Examples in [`kfsw-modules`](https://github.com/dgonzalez97/kfsw-modules):
a UHF radio, board buttons and LEDs, an MCU temperature sensor, and
`gpredict` pass tracking.

## Services

- **Parameters:** named values with validation, remote access, callbacks and optional persistence.
- **CSP:** communications router, with routes selecting UART/KISS or CAN links.
- **Files:** upload, download, list, create directories and remove files or empty
  directories (`ftp rm`), with CRC32 and RDP.
- **Firmware update:** binaries over FTP, with MCUboot test,
  confirm, and rollback. FWU lite sends blocks over CSP without a filesystem.
- **Commands and events:** a shell and remote commanding.
- **Health:** component deadlines, control and watchdog.
- **Housekeeping:** collect groups of parameters and forward telemetry to Yamcs.
- **Ground nodes:** the same application and services built for Linux.

## KFSW on Linux

The local demo connects Linux nodes using CSP/KISS.

![Building a node and bringing up a link](docs/media/getting-started.gif)

```bash
./k-fsw/tools/k-ground init
```

```bash
./k-fsw/tools/k-ground run kfsw-gnd-uhf --link-listen uhf-ops
```

```bash
./k-fsw/tools/k-ground run kfsw-ops --link-connect uhf-ops
```

Run the listener and connector in separate terminals, in that order.
Enter `csp ping 16` at the operator prompt. The
[ground guide](docs/ground/index.md) covers the configuration and the
other ground roles.

### Parameters

`param whichtables` lists the local tables, `param table <id>` prints one with
its values and `param listall` prints every parameter. In the demo above, run
`param whichtables 16` at the operator prompt to list the gateway's tables.

Remote access uses [Space Inventor's libparam](https://github.com/spaceinventor/libparam).

![Reading and writing parameters across a link](docs/media/param-over-a-link.gif)

### Files

Uploads and downloads check size and CRC32 before committing the file.
RDP handles retransmission.

![A file sent and fetched back](docs/media/file-transfer.gif)

### Firmware update

Send a signed image over FTP or FWU lite, boot it, then confirm it. FTP uploads
to `/firmware.bin` schedule a test boot after verification. FWU lite
separates upload from `fwu_lite flash`.

On the MCUboot targets, a permanent Golden image takes over when the boot
budget runs out or the application image is invalid. See the [update guide](docs/fwu/README.md).

![Firmware update over a radio link](docs/media/firmware-update-over-radio.gif)

## Hardware

NUCLEO-L496ZG is the current MCU reference. Bench tests cover
parameters, files, commands, events, CAN, housekeeping, and firmware updates.
See [targets](docs/targets/index.md).

[Project status](docs/status/index.md) records tested configurations and limits.

## Targets

| Target | Board | Architecture | Links | What has been tested |
| --- | --- | --- | --- | --- |
| `linux` | `native_sim/native/64` | x86-64 host | KISS over a PTY; optional CAN via SocketCAN | Reference services and optional profiles |
| `nucleo_l496zg` | STM32 Nucleo L496ZG | Arm Cortex-M4 | KISS on USART3; optional CAN on PD0/PD1 | Reference services and optional profiles |
| `nucleo_f746zg` | STM32 Nucleo F746ZG | Arm Cortex-M7 | CAN and UART/KISS through profiles | Second CSP node and Golden prototype; software builds only, HIL NOT RUN |
| `frdm_k64f` | NXP FRDM-K64F | Arm Cortex-M4 | OpenSDA UART console | Shell only. Full services are outside the 2.0 scope. |
| `rpi_pico_w` | Raspberry Pi Pico W | Arm Cortex-M0+ | USB CDC ACM console | Core services, UART0 CSP and persistent LittleFS; recorded software build success, service HIL NOT RUN |

### Identifying a board

The ID is shown by `status` and
`version`, and the ground can read it with `param get <node> board_hw_id`:

```text
@BOOT sw=v1.0.1 board=nucleo_l496zg/stm32l496xx unit=203037324d46500c0010001f ...
```

![A ground node talking to three boards over CAN and radio](docs/media/multi-board-can.gif)

Here a ground node talks to an STM32 and a Kinetis over CAN, and to an RP2040
over a UHF radio.

## Mission control

[Yamcs](https://yamcs.org/) records housekeeping telemetry. The
[kfsw-yamcs](https://github.com/dgonzalez97/kfsw-yamcs) configuration is a
submodule under `ground-station/yamcs`:

```bash
cd k-fsw/ground-station/yamcs
./mvnw yamcs:run
```

The host bridge pulls housekeeping samples over CSP and forwards them to Yamcs.
Report definitions generate both the node configuration and the mission database.
Configure housekeeping through K-FSW commands.

The [ground guide](docs/ground/index.md) has a working demo.

## Testing

Preview software checks or a bench selection from the workspace root.
The second command reads the Robot catalog and prints a YAML plan offline.

```bash
./k-fsw/tools/ci/all.sh --plan
./k-fsw/tests/hil/run.sh --plan board-can --exclude destructive
```

Running this CAN selection interrupts traffic on the bench adapter during
the unacknowledged-frame test. The preview leaves the adapter untouched.

Run selected stages with `./k-fsw/tools/ci/all.sh --stage quality --stage docs`.
Run `./k-fsw/tools/ci/all.sh` for the whole software suite. Physical tests
require a confirmed fixture and can replace firmware and stored settings.

[Test commands and bench setup](docs/testing/index.md) |
[Coverage](https://dgonzalez97.github.io/k-fsw/main/coverage/)

![Hardware test suite running](docs/media/hardware-test-robot.gif)

![Robot report from a physical run](docs/media/hil-robot-report.png)

## Development

Check the [contribution guide](docs/development/index.md).

## License

Licensed under [Apache 2.0](LICENSE). Third-party dependencies retain their
own licences.
