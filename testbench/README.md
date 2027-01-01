# Hardware testbench

For a first run on Linux, use the [software tests](../tests/README.md).
Preview the Robot plan from the west workspace without connecting a probe.

```bash
./k-fsw/tests/hil/run.sh --plan software
```

## Choose a bench

| Connection | Robot selection | Setup |
| --- | --- | --- |
| Console | `terminal`, `board` | [Target and console](../docs/targets/index.md) |
| KISS over UART | `board-uart` | A separate UART for CSP |
| CAN | `board-can` | A CAN transceiver and terminated bus |
| UHF | `radio` | [Radio setup](radio-uhf/README.md) |

Keep shared scenarios and Robot fixtures in [tests/hil](../tests/hil/).
For a new board, start with [its target files](../app/boards/README.md)
and a separate wiring profile. Check the probe, console and routes before
running a physical test.

## Example with CAN and encrypted UHF

The [NUCLEO profile](profiles/nucleo-testbench.conf) and its
[overlay](profiles/nucleo-testbench.overlay) set the identity, parameter
timeout and radio baud rate. Add them to the MCUboot, firmware update, CAN
and crypto configuration with `KFSW_EXTRA_CONF_FILE` and
`KFSW_EXTRA_DTC_OVERLAY_FILE`.

Keep local `bench.env` files private. Source yours from its current location
or copy the [Holybro example](radio-uhf/holybro/bench.env.example) outside the repository.
