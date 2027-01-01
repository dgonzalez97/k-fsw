# K-FSW tools

Run commands from the west workspace with the Zephyr environment active.

```bash
./k-fsw/tools/build.sh --list-targets
./k-fsw/tools/build.sh --list-profiles
./k-fsw/tools/kfsw-linux build
./k-fsw/tools/kfsw-linux run -flash_in_ram
```

| Task | Entry point |
| --- | --- |
| Build a target | `./k-fsw/tools/build.sh linux` |
| Select extra features | `./k-fsw/tools/build.sh linux --profile linux-temperature` |
| Run [software tests](../tests/README.md) | `ci/unit.sh`, `ci/integration.sh`, `ci/robot.sh` |
| Generate the HTML manual | `./k-fsw/tools/ci/docs.sh` |
| Work with a board | `flash.sh`, `serial.sh`, `debug.sh` and `debugserver.sh` take a target name |
| Set up a ground node | [Ground station guide](../docs/ground/index.md) |

Use an explicit target for hardware. The build, flash, serial and debug
commands share [the default target](../config/default-target).
Check the probe and wiring before flashing. See [board files](../app/boards/README.md)
and [bench profiles](../testbench/README.md).
