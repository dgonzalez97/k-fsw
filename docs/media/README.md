# README tables and terminal demos

The [services](services.svg), [modules](modules.svg) and [tests](tests.svg)
tables are large-print copies of the [project README](../../README.md).
After editing a table in the README, run `python3 tools/docs/readme-tables.py`
from the repository root to regenerate the SVGs.

## Linux terminal recordings

With `socat` installed, run `./k-fsw/tests/csp-smoke.sh --terminal` from the
west workspace. These recordings show the output from two K-FSW processes
connected over KISS. Press Ctrl-D to close the terminal.

[Ping and identify node 2](two-linux-nodes.gif) · [Wireshark capture](wireshark-csp2.png) · [Yamcs replay](yamcs-housekeeping.png)

### Change a parameter over CSP

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="param-over-a-link-dark.gif">
  <img src="param-over-a-link.gif" alt="Node 2 saves 8,000 ms, verifies the snapshot, refuses zero and retains the accepted interval.">
</picture>

### Replace a file and read it back

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="file-transfer-dark.gif">
  <img src="file-transfer.gif" alt="After 4,096 bytes are replaced with 127, the remote size and CRC match the shorter file.">
</picture>

## Earlier bench demo

[Identify three boards](multi-board-can.gif) shows an older firmware revision.
See the [shell guide](../commands/index.md) for current commands.

## Regenerate diagrams

Run `tools/docs/diagrams.sh` for the Graphviz sources and
`python3 tools/docs/transfer-diagrams.py` for the RDP and FTP sequences.
