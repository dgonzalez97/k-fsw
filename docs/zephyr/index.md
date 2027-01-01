# Zephyr integration<!-- {#zephyr_integration} -->

## Zephyr

Zephyr supplies the kernel, drivers, shell, filesystems and build tools. Its native
simulator runs the application on Linux.

| Input | Describes |
| --- | --- |
| Kconfig | Software features |
| Devicetree | Devices and their wiring |

K-FSW modules and services call Zephyr APIs directly.

## Kernel use

| Primitive | K-FSW use |
| --- | --- |
| Thread | Router, service workers, shell, application |
| Mutex | Shared parameter, persistence, storage, and client state |
| Workqueue | Deferred device work such as button debounce |
| Timeout and sleep | Bounded waits and periodic work |
| Spinlock | Short event-ring updates |

Calls that wait on a mutex, the filesystem or the network must run in a thread. Check
each public API before calling it from an ISR.

See Zephyr's [threads](https://docs.zephyrproject.org/4.4.0/kernel/services/threads/index.html)
and [mutexes](https://docs.zephyrproject.org/4.4.0/kernel/services/synchronization/mutexes.html).

## Devices

Devicetree identifies an instance and Zephyr creates its `struct device`. Check
`device_is_ready()` before using the driver API.

| Chosen node | Consumer |
| --- | --- |
| UART | KISS adapter |
| Flash partition | LittleFS volume, used through Zephyr's filesystem calls once mounted |

See the [device model](https://docs.zephyrproject.org/4.4.0/kernel/drivers/index.html).

## Kconfig

Kconfig selects features. Devicetree identifies the devices they use.

![A board builds from two inputs, the resolved Kconfig options and the devicetree with its overlays.](../media/board-build.svg)

Start with `app/prj.conf`. Zephyr merges the board's `.conf` and any
selected profiles. Check the result in the build directory.

```bash
./k-fsw/tools/build.sh linux
grep '^CONFIG_KFSW_' build/linux/zephyr/.config
less build/linux/zephyr/zephyr.dts
```

To change it, edit the source `.conf` or Kconfig file and rebuild.

`CONFIG_KFSW_*` symbols select every service, adapter and limit. Kconfig checks the
dependencies. Remote parameters need PARAM and CSP. FTP needs CSP and storage. The
golden recovery image drops the shell and the file services through
`config/profiles/nucleo-golden.conf` alone.

See the [Kconfig guide](https://docs.zephyrproject.org/4.4.0/build/kconfig/index.html).

### Browsing the options

Build the target first. The chooser needs a configured build directory.

```bash
source .venv/bin/activate
west build -t menuconfig -d build/nucleo_l496zg
```

![The chooser on a configured build directory](../media/menuconfig-root.png)

| Key | Action |
| --- | --- |
| Arrow keys | Move |
| Space | Toggle |
| `/` | Search the whole tree |
| `?` | Show the value's origin, defining file and line, dependents and menu path |
| `C` | Add the symbol name to each line, as used in a `.conf` file |

`west build -t guiconfig` opens the same options in a window and needs an X display.

Look up `CONFIG_SHELL_STACK_SIZE` and `CONFIG_CSP_BUFFER_COUNT` under their
own subsystems. K-FSW has one menu per repository.

```text
  K-FSW platform             kfsw-platform
  K-FSW communications       kfsw-comms
  K-FSW services             kfsw-services
  K-FSW reusable modules     kfsw-modules, one submenu per module
  K-FSW application          k-fsw/app
```

`K-FSW application` is the first entry at the top. The other four are under `Modules`.

![The K-FSW repositories under the Modules menu](../media/menuconfig-modules.png)

Options are nested by dependency. Turning off a service takes its ports, stacks and
limits with it.

![The services menu with symbol names shown](../media/menuconfig-services.png)

![Symbol information for a single option](../media/menuconfig-symbol.png)

### Keeping what you chose

The chooser writes `build/<target>/zephyr/.config`, which a pristine build regenerates
from the `.conf` files. `tools/build.sh` uses `west build -p auto`. `tools/golden.sh` and
CI use `always`.

To keep a change, print the difference in `.conf` format. This example turns on remote
execution in a build without it.

```bash
cp build/nucleo_l496zg/zephyr/.config /tmp/before
west build -t menuconfig -d build/nucleo_l496zg
python3 zephyr/scripts/kconfig/diffconfig -m \
  /tmp/before build/nucleo_l496zg/zephyr/.config
```

```text
CONFIG_KFSW_REMEXEC=y
CONFIG_KFSW_REMEXEC_CSP_PORT=8
CONFIG_KFSW_REMEXEC_MAX_ENTRIES=16
CONFIG_KFSW_REMEXEC_OUTPUT_MAX=200
CONFIG_KFSW_REMEXEC_SERVER_PRIORITY=3
CONFIG_KFSW_REMEXEC_SERVER_STACK_SIZE=3072
CONFIG_KFSW_REMEXEC_TIMEOUT_MS=5000
```

Keep only the first line here, because the other six are Kconfig defaults. Put it in the
target's board file, such as `app/boards/nucleo_l496zg.conf`, or in a profile under
`config/profiles/` for a variant.

To find the file and line that set an option, read
`build/<target>/zephyr/.config-trace.json`.

### A composition with profiles

List the available fragments and try CAN with CSP 1 on the L496. The `+ overlay` label
means the profile supplies both software options and hardware bindings.

```bash
./k-fsw/tools/build.sh --list-profiles
./k-fsw/tools/build.sh nucleo_l496zg --profile nucleo-can --profile csp-v1
west build -t menuconfig -d build/nucleo_l496zg+nucleo-can+csp-v1
```

- Each `--profile NAME` appends `config/profiles/NAME.conf` and, when present,
  `NAME.overlay` after the files supplied through `KFSW_EXTRA_CONF_FILE` and
  `KFSW_EXTRA_DTC_OVERLAY_FILE`.
- Use each profile once. Fragments apply in the given order.
- The output path includes each profile unless `KFSW_BUILD_DIR` is set. Keep one directory
  per composition to avoid reusing a cached configuration.
- The option does not check board compatibility or set up sysbuild, a signing key or
  MCUboot. Follow the update guide for those.

For Linux, pass the same ordered names to the launcher. Each combination gets its own
build and simulated flash under `KFSW_OUTPUT_ROOT`. Repeat the build after changing source
files.

```bash
./k-fsw/tools/kfsw-linux build --profile linux-temperature
./k-fsw/tools/kfsw-linux run --profile linux-temperature -flash_in_ram
```

- Omit `-flash_in_ram` to keep settings across runs.
- For an existing custom build, set `KFSW_BUILD_DIR` and omit `--profile`. The launcher
  requires a compiled executable in that directory.
- Semihosting requires a supported Cortex-M target.

For CSP 1 on the two Linux test nodes, set `KFSW_CSP_VERSION=1` on both build and run
commands.

```bash
KFSW_CSP_VERSION=1 ./k-fsw/tools/kfsw-linux build
KFSW_CSP_VERSION=1 ./k-fsw/tests/build-linux-node2.sh
KFSW_CSP_VERSION=1 ./k-fsw/tools/run-linux.sh --node 1 --uart_stdinout
# In a second terminal
KFSW_CSP_VERSION=1 ./k-fsw/tools/run-linux.sh --node 2 --uart_stdinout
```

| `KFSW_CSP_VERSION` | Node 1 and node 2 paths under `KFSW_OUTPUT_ROOT` (default `build`) |
| --- | --- |
| `1` | `linux-csp1` and `tests/linux-node2-csp1` |
| Unset or `2` | `linux` and `tests/linux-node2` |

An explicit `KFSW_BUILD_DIR` overrides the path for either node.

### Finding a setting

| Menu | What to change | Definition |
| --- | --- | --- |
| K-FSW application | Health deadline and startup budgets | `app/Kconfig.startup` |
| K-FSW application | Router probe and receiver deadlines, when CSP and health are on | `app/Kconfig.csp_liveness` |
| K-FSW platform | Boot attempts, storage, watchdog and reset notes | `kfsw-platform/Kconfig` |
| K-FSW communications | Node address, version and routes | `kfsw-comms/Kconfig` |
| K-FSW communications | Interfaces and transport queues | `kfsw-comms/Kconfig.uart`, `Kconfig.can` and `Kconfig.zmq` |
| K-FSW communications | CSP signing and authentication for service sockets and PARAM updates | `kfsw-comms/Kconfig.hmac` |
| K-FSW services | Parameter tables and CSP access | `kfsw-services/Kconfig.param` |
| K-FSW services | Firmware transfer, recovery and boot policy | `kfsw-services/Kconfig.fwu` and `Kconfig.boot` |

For a new service, include its fragment from `kfsw-services/Kconfig` in the intended menu
order. Keep the enabling symbol and dependent options together. The first matching default
wins. Run the menu checks from the workspace root with
`.venv/bin/python -B -m unittest discover -s kfsw-services/tests`.

## Devicetree

Use overlays for hardware instances, pins, baud rates and flash regions. The NUCLEO
UART/KISS profile uses:

```text
Kconfig:     CONFIG_KFSW_CSP_KISS_UART=y
chosen:      kfsw,csp-uart = &usart3
UART:        PD8/PD9, 115200 baud, 8N1
```

| Chosen node | Selects | NUCLEO |
| --- | --- | --- |
| `kfsw,storage-partition` | Storage partition | |
| `kfsw,tmp-disk` | `zephyr,ram-disk` behind `/kfsw/tmp` | SRAM2, with `ram-region = <&sram1>` |
| `kfsw,lastwords-ram` | Small region for the reset note | Last 32 bytes of SRAM2 |

Flight and Golden are linked separately and find the reset note at the same address.
Without `kfsw,lastwords-ram` the note stays in `__noinit` memory of the running image.
Multi-link profiles declare separate named interfaces, see @ref communications.

Inspect `build/<target>/zephyr/zephyr.dts` to confirm the final hardware description. See
the [devicetree guide](https://docs.zephyrproject.org/4.4.0/build/dts/index.html)
and [overlay how-to](https://docs.zephyrproject.org/4.4.0/build/dts/howtos.html).

## Boards and K-FSW targets

| K-FSW target | Zephyr board |
| --- | --- |
| `linux` | `native_sim/native/64` |
| `nucleo_l496zg` | `nucleo_l496zg` |
| `nucleo_f746zg` | `nucleo_f746zg` |
| `frdm_k64f` | `frdm_k64f/mk64f12` |
| `rpi_pico_w` | `rpi_pico/rp2040/w` |

| Path | Content |
| --- | --- |
| `config/targets/<target>.env` | Board mapping and tool defaults |
| `app/boards/` | Board configuration and overlays |
| `config/profiles/` | Optional compositions |

See @ref targets for supported features and bench results. For new hardware, start with
Zephyr's [board-porting guide](https://docs.zephyrproject.org/4.4.0/hardware/porting/board_porting.html).

## west

Before switching branches or updating Zephyr, follow the patch removal steps in
@ref update_workspace. Keep local dependency edits separate.

From the workspace root:

```bash
. .venv/bin/activate
west manifest --validate
west update
./k-fsw/tools/zephyr-patch.sh
```

`west update` checks out the revisions in `west.yml` and leaves dependencies on a detached
HEAD. See @ref development for how to work on a dependency branch. `west build`,
`west flash` and `west debug` invoke Zephyr's tooling.

See the [west guide](https://docs.zephyrproject.org/4.4.0/develop/west/index.html).

## Build output

| File under `build/<target>/` | Use |
| --- | --- |
| `zephyr/.config` | Resolved software selection |
| `zephyr/zephyr.dts` | Resolved devices and wiring |
| `zephyr/include/generated/` | Generated configuration headers |
| `compile_commands.json` | Compiler flags, include paths, IntelliSense |
| `zephyr/zephyr.elf` | Symbols and source debugging |

Regenerate these files by rebuilding. See the
[CMake build guide](https://docs.zephyrproject.org/4.4.0/build/cmake/index.html).
