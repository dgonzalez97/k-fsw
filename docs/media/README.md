# README tables and terminal demos

The [services](services.svg), [modules](modules.svg) and [tests](tests.svg)
tables are large-print copies of the [project README](../../README.md).
After editing a table in the README, run `python3 tools/docs/readme-tables.py`
from the repository root to regenerate the SVGs.

## Terminal recordings

These short excerpts use the light and dark terminal colours from
[kfsw.space](https://kfsw.space/). The commands and results are condensed
for readability. Animation speed does not represent link or build time.
The [project README](../../README.md) shows a Linux CSP capture in Wireshark,
a housekeeping frame in Yamcs and the Robot software suite results.

## Change a parameter over CSP

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="param-over-a-link-dark.gif">
  <img src="param-over-a-link.gif" alt="Node 1 accepts 8,000 ms, refuses 50 ms and retains the accepted interval.">
</picture>

## Replace a file and restart the receiver

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="file-transfer-dark.gif">
  <img src="file-transfer.gif" alt="After 4,096 bytes are replaced with 127, the remote size and CRC match the shorter file.">
</picture>

## Archived bench recordings

The next three excerpts show earlier firmware and hardware arrangements.
For current syntax and prerequisites, read the [shell reference](../commands/index.md)
and [firmware update guide](../fwu/README.md).

### Identify three boards

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="multi-board-can-dark.gif">
  <img src="multi-board-can.gif" alt="A ground node identifies a NUCLEO, a Kinetis and an RP2040 over two different links.">
</picture>

### Verify an update before confirming it

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="firmware-update-over-radio-dark.gif">
  <img src="firmware-update-over-radio.gif" alt="An operator checks the updated revision after a test boot and confirms it locally.">
</picture>

### Verify a guarded reboot

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="reboot-with-a-pin-dark.gif">
  <img src="reboot-with-a-pin.gif" alt="A wrong PIN is refused. The node answers a ping after an authorized restart. Both PINs are hidden.">
</picture>
