# Contributing

Branch from `develop` and open your pull request against it. Use a subject
such as `[TEST][COMMS] UART recovery after a dropped frame`. Keep internal
tracking IDs out of public guides and commit subjects.

## Where a test belongs

Group new tests by purpose. Keep unit suites in `tests/unit/`, build
checks in `tests/build/` and shared protocol cases in `tests/comms/`.
Use `tests/boards/<target>/` for board-only checks and fixtures. Keep
probe selection and wiring in a [bench profile](testbench/README.md).

Give each group a short README with prerequisites and a one-test command.
When moving an existing test, preserve its ID and callers. Check imports,
CI discovery, requirement links and executed case counts.

## Adding a board

Start with the [shell example](app/boards/README.md). Keep pin mappings in
devicetree and feature choices in Kconfig. Check the Linux build independently
of board files. Report software and physical results separately.

Run the relevant [checks](tests/README.md) from the west workspace.
See the [contributing guide](docs/development/index.md) for dependency
changes and pull requests.
