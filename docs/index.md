# K-FSW flight software manual<!-- {#k_fsw_manual} -->

Build a flight computer, a subsystem or a ground station from the same
Zephyr application. Choose services in Kconfig and connect devices in
devicetree.

## Run a Linux node

After @ref getting_started, run these commands from the west workspace.

```bash
./k-fsw/tools/kfsw-linux build
./k-fsw/tools/kfsw-linux run -flash_in_ram
```

At the shell, try `status`, `param whichtables` and `csp info`.

## Choose a task

- **Connect two nodes.** @ref communications covers CSP, UART/KISS and CAN.
  Use @ref ground to receive telemetry in Yamcs.
- **Operate a node.** Look up @ref commands and @ref services.
  See @ref icd for command IDs, parameters and build options.
- **Recover a node.** Check @ref fault_recovery before a @ref firmware_update.
- **Port or test a build.** Start with @ref targets and @ref testing.
  Check @ref project_status for results on each board.

## How the parts fit

![The application selects modules, services, communications and platform support.](media/layout.svg)

The west manifest pins the four libraries. See @ref architecture,
@ref zephyr_integration and @ref api_reference for implementation details.
For a first change, follow @ref development.
