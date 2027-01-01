# K-FSW (KFSW) flight software manual<!-- {#k_fsw_manual} -->

K-FSW uses Zephyr to run flight software on satellite computers and subsystems.
Use Kconfig to select the services each node needs, from housekeeping and
health monitoring to file transfers and firmware updates. Add modules for
the devices on that node. Nodes communicate over CSP using UART/KISS or CAN.

## Start here

| Task | Page |
| --- | --- |
| Build and run a Linux node | @ref getting_started |
| Flash a board and check its interfaces | @ref targets |
| Connect a ground node or record telemetry in Yamcs | @ref ground |

## Reference

| Topic | Page |
| --- | --- |
| Shell syntax and examples | @ref commands |
| Parameters, persistence, logging, files, commands, events | @ref services |
| CSP addresses, routes, UART/KISS, and CAN | @ref communications |
| Upload, boot, confirm, and roll back an image | @ref firmware_update |
| Every parameter and command, generated from the image | @ref icd |
| Public C headers and functions | @ref api_reference |

## Repository layout

![K-FSW repositories](media/layout.svg)

`k-fsw` selects the modules and services, connects them to the board's
devices and sets the startup order. The west manifest (`west.yml`) pins
the revisions of the four libraries used by the application.

## Zephyr

Zephyr provides the RTOS, device drivers, board support, Kconfig, devicetree,
and build tools. Its native simulator runs the application on Linux, so
service and link tests can run before hardware is available.

Each target describes its hardware in devicetree and selects features in
Kconfig. The services use Zephyr APIs, so a port to another RTOS must adapt
the kernel, driver and filesystem calls. See @ref zephyr_integration.

CSP is optional. Local parameters, persistence, logging and the shell work
without it.

## First run

From a configured west workspace:

```bash
./k-fsw/tools/kfsw-linux build
./k-fsw/tools/kfsw-linux run
```

After `@READY`, try `status`, `param whichtables`, `storage info`, and `csp info`.
See @ref getting_started for workspace setup.

## Development

- @ref architecture covers repositories, startup and configuration.
- @ref development covers branches, dependency changes and pull requests.
- @ref testing covers software checks and hardware tests.
- @ref project_status lists bench results and known limits.

Linux and NUCLEO-L496ZG are the reference targets. The FRDM-K64F runs a
shell-only image. The NUCLEO-F746ZG build provides a second CSP node and
the Pico W build includes the core services. Both builds still need board
tests.
