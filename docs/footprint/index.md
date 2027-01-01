# Memory footprint<!-- {#footprint} -->

<!-- [TOC] -->

The reports show how much flash and RAM the NUCLEO-L496ZG firmware uses.
Select a directory in either chart to see its files, then select a file
to see the size of each symbol.

- <a href="footprint/rom.html">Flash usage</a> · <a href="footprint/rom.txt">Flash report (text)</a>
- <a href="footprint/ram.html">RAM usage</a> · <a href="footprint/ram.txt">RAM report (text)</a>

The reference build uses a larger share of RAM than flash. To check how much
space remains, compare the `FLASH` and `RAM` totals in the linker output
from `./k-fsw/tools/build.sh nucleo_l496zg`. Use the board build for this
comparison. The Linux simulator runs on the host and has a different memory
layout.

## Generate the reports locally

GitHub Pages builds the reports from the same commit as the manual.
A local documentation build skips this step. To generate both reports,
run these commands from the workspace root.

```bash
./.venv/bin/pip install plotly
./k-fsw/tools/ci/footprint.sh
```

The script builds `nucleo_l496zg` by default. It runs Zephyr's `rom_report`
and `ram_report` targets and writes the charts and text files to
`build/footprint/`. Set `KFSW_FOOTPRINT_TARGET` to select another target.

To inspect RAM usage in an existing build, run the target directly.

```bash
west build -d build/nucleo_l496zg -t ram_report
```

## puncover

[puncover](https://github.com/HBehrens/puncover) shows call graphs and stack
usage for each function. Start its local web server from the workspace root.

```bash
./.venv/bin/pip install puncover
west build -d build/nucleo_l496zg -t puncover
```

Open the address printed in the terminal. See Zephyr's
[optimization tools](https://docs.zephyrproject.org/4.4.0/develop/optimizations/tools.html).
