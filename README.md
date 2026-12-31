<p align="center">
  <a href="https://kfsw.space/"><img src="docs/media/k-fsw.svg" width="327" alt="K-FSW"></a>
</p>

# Flight software for CubeSats

**K-FSW is a modular flight computer application built on Zephyr.**
Bring your payload driver and define its parameters and commands. K-FSW can
collect telemetry, route commands over CAN or serial, store files and, on
MCUboot targets, roll back an unconfirmed update. Flight and ground teams
can run both ends of the link on a laptop while the board is in design.

[Try the interactive demo](https://kfsw.space/) · [Set up a workspace](docs/getting-started/index.md) · [Browse commands](docs/commands/index.md) · [See tested configurations](docs/status/index.md)

## What comes with a node

| What your team needs | What you can reuse |
| --- | --- |
| Change a setting from the ground | [Parameters and commands](docs/services/index.md) with range checks, access control and optional persistence |
| Get a measurement to mission control | [Housekeeping and Yamcs](docs/ground/index.md#telemetry-in-yamcs) with a shared report definition for the node and the ground database |
| Connect a subsystem | [CubeSat Space Protocol (CSP)](docs/communications/index.md) with per-destination routes over CAN and UART/KISS |
| Run a pass | [Stored procedures, scheduled commands, event logs and limits](docs/services/index.md) |
| Move a file or update a node | [File transfer](docs/ground/index.md#moving-a-file-between-ground-nodes) with length and CRC checks, [firmware updates](docs/fwu/README.md) with MCUboot trial boots and rollback |
| Diagnose a fault | [Startup checks, watchdogs and thread diagnostics](docs/commands/index.md), plus a Golden recovery image on configured targets |

Choose services in Kconfig and describe the wiring in devicetree.
The [architecture guide](docs/architecture/index.md) shows where your module fits.

## K-FSW on Linux

**Can the ground tell a missing sensor from a cold spacecraft?** Try it
with the temperature module. You will set an alarm threshold, collect one
housekeeping report and check the same bytes from the ground.

Use the [Linux setup guide](docs/getting-started/index.md#host-requirements)
with the `develop` branch for this example. Run commands from the west
workspace, one directory above `k-fsw/`.

### 1. Start the flight node

```bash
./k-fsw/tools/kfsw-linux run --profile linux-temperature -flash_in_ram
```

The first run builds the image. Note the path printed for `uart_1`, such
as `/dev/pts/7`. Wait for `@SERVICES ok failures=0` and `@READY`.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/getting-started-dark.gif">
  <img src="docs/media/getting-started.gif" alt="The Linux flight node starts and temp status reports that the sensor is absent.">
</picture>

### 2. Set the alarm and collect a sample

At the flight prompt, set the alarm to 80 °C in thousandths of a degree.
Report 0 reads the temperature, validity flag and alarm threshold from table 51.

```text
temp status
param set temp_alarm_mc 80000
hk define 0 51:0 51:16 51:24
hk collect 0
hk get 0
```

### 3. Read the report from the ground

In a second terminal at the workspace root, substitute your `uart_1` path.

```bash
./k-fsw/tools/kfsw-linux hk --device /dev/pts/7 --node 1 --once --yamcs none
```

The last nine bytes should match the payload from `hk get 0`,
`800000000000013880`.

| Temperature | Valid | Alarm threshold |
| --- | --- | --- |
| `80000000` | `00` | `00013880` |
| Sensor unavailable | Discard this reading | 80 °C |

The ground can still read the threshold when the sensor is absent. Press
Ctrl-C in the first terminal to discard the simulated flash. Next, [try an
invalid threshold](docs/getting-started/index.md#trace-a-temperature-setting-into-housekeeping)
or [plot a report in Yamcs](docs/ground/index.md#telemetry-in-yamcs).

## Add a payload

Start with the [temperature module](https://github.com/dgonzalez97/kfsw-modules/tree/develop/temperature-sensor-example).
[Adapt its Zephyr sensor interface, table and command](docs/getting-started/index.md#add-a-module).
Use the [module tests](https://github.com/dgonzalez97/kfsw-modules/tree/develop/tests/temperature_sensor_example)
to check that the ground interface stays the same when you connect a real sensor.

To explore the options, run `./k-fsw/tools/kfsw-linux build` for the default
image, then `.venv/bin/west build -t menuconfig -d build/linux`. Press `/` and search
for `^KFSW_TEMP_EXAMPLE$`. Save the [settings you want to share](docs/zephyr/index.md)
in a profile so everyone on the team can build the same image.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/menuconfig-dark.gif">
  <img src="docs/media/menuconfig.gif" alt="In menuconfig, search for KFSW_TEMP_EXAMPLE, press y and inspect the default 85 °C alarm.">
</picture>

## Test before you flash

Use the default Linux build from the previous step. These [Robot Framework
tests](tests/README.md#robot-framework) check readiness and the restart
counter without connecting to a board.

```bash
git -C k-fsw submodule update --init --recursive tests/platform/robot-terminal-runner
.venv/bin/python -m pip install -r k-fsw/tests/hil/requirements.txt
./k-fsw/tests/hil/run.sh -s Boot -i software
```

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/hardware-test-robot-dark.gif">
  <img src="docs/media/hardware-test-robot.gif" alt="Robot passes both hosted boot checks. The restart counter advances from 1 to 2.">
</picture>

**Linux and NUCLEO-L496ZG are the 2.0 reference targets.** Review the
[board profiles](docs/targets/index.md) and [preview a bench run](docs/testing/index.md#plan-a-robot-run-offline)
before connecting hardware. Physical tests can replace firmware or erase
settings. Check timing, memory margins and recovery on your mission hardware.

<details>
<summary>More terminal demos and source repositories</summary>

[Terminal demos](docs/media/README.md) show how a node rejects a bad setting
and how a file survives a restart. The gallery also includes three archived
bench recordings.

The [west manifest](west.yml) pins [modules](https://github.com/dgonzalez97/kfsw-modules),
[services](https://github.com/dgonzalez97/kfsw-services),
[communications](https://github.com/dgonzalez97/kfsw-comms) and
[platform support](https://github.com/dgonzalez97/kfsw-platform).

</details>

[Documentation](https://dgonzalez97.github.io/k-fsw/) · [Software CI](https://github.com/dgonzalez97/k-fsw/actions/workflows/ci.yml) · [Contributing](docs/development/index.md) · [Apache 2.0](LICENSE)
