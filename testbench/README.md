# Testbench

Bench-specific profiles, wiring overlays, peer applications and radio scripts
live here. The HIL scenarios and their Robot fixtures stay in `tests/hil/`.
Run them through the existing `tests/hil/run.sh` shapes: `software`, `terminal`,
`board`, `board-uart`, `board-can` and `radio`.

- `radio-uhf/holybro/` contains the Holybro radio bench. See its
  [setup and commands](radio-uhf/holybro/README.md).
- `profiles/nucleo-testbench.conf` and its matching overlay set the combined
  CAN and encrypted UHF bench identity, parameter timeout and radio baud rate.
  Add them to the MCUboot, firmware-update, CAN and crypto configuration used
  by the bench through `KFSW_EXTRA_CONF_FILE` and
  `KFSW_EXTRA_DTC_OVERLAY_FILE`.

Local `bench.env` files are ignored and are not moved with tracked material.
Continue sourcing an existing file from its current location, or create one
outside this repository from `radio-uhf/holybro/bench.env.example`.
