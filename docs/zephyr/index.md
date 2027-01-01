# Zephyr integration<!-- {#zephyr_integration} -->

<!-- [TOC] -->

## Zephyr

Zephyr supplies the RTOS kernel, drivers, board descriptions, shell,
filesystems, and build tools used by K-FSW. Its native simulator runs the
application on Linux for service and integration tests.

Kconfig selects software features. Devicetree describes the devices and
their wiring. This keeps board details out of the services.

K-FSW modules and services call Zephyr APIs directly. A port to another
RTOS must adapt their kernel, device, storage and build dependencies as
well as the platform layer.

## Kernel use

| Primitive | K-FSW use |
| --- | --- |
| Thread | Router, service workers, shell, application |
| Mutex | Shared parameter, persistence, storage, and client state |
| Workqueue | Deferred device work such as button debounce |
| Timeout and sleep | Bounded waits and periodic work |
| Spinlock | Short event-ring updates |

Calls that wait on a mutex, the filesystem or the network must run in a thread.
Check each public API before calling it from an ISR. UART reception ingests
bytes and leaves packet routing to the CSP router thread.

See Zephyr's [threads](https://docs.zephyrproject.org/4.4.0/kernel/services/threads/index.html)
and [mutexes](https://docs.zephyrproject.org/4.4.0/kernel/services/synchronization/mutexes.html).

## Devices

Devicetree identifies an instance; Zephyr creates its `struct device`.
Check `device_is_ready()` before using the driver API.

For example, a chosen UART selects the device consumed by the KISS adapter.
A chosen flash partition selects the LittleFS volume. K-FSW services use
Zephyr's filesystem calls once storage is mounted.

See the [device model](https://docs.zephyrproject.org/4.4.0/kernel/drivers/index.html).

## Kconfig

Every service, adapter and limit is a Kconfig symbol. The golden recovery
image drops the shell and the file services by configuration alone
(`config/profiles/nucleo-golden.conf`), from the same tree as the full
composition.

Configuration is combined at build time:

```text
app/prj.conf
  + app/boards/<board>.conf
  + optional profile .conf
  -> build/<target>/zephyr/.config
```

`CONFIG_KFSW_*` symbols select services and their startup and shell code.
Dependencies are checked by Kconfig: remote parameters need PARAM and CSP;
FTP needs CSP and storage.

Inspect the generated result from the workspace root:

```bash
grep '^CONFIG_KFSW_' build/linux/zephyr/.config
```

Change the source `.conf` or Kconfig file and rebuild.
See the [Kconfig guide](https://docs.zephyrproject.org/4.4.0/build/kconfig/index.html).

### Browsing the options

Zephyr ships the same terminal chooser the Linux kernel uses. It needs a build
directory that has already been configured, so build the target first:

```bash
source .venv/bin/activate
west build -t menuconfig -d build/nucleo_l496zg
```

![The chooser on a configured build directory](../media/menuconfig-root.png)

Arrow keys move, space toggles, `/` searches the whole tree and `?` shows where
a symbol is defined and what depends on it. `west build -t guiconfig` opens the
same thing as a window instead, which needs an X display.

It lists every option the build knows, not only K-FSW's: `CONFIG_SHELL_STACK_SIZE`
and `CONFIG_CSP_BUFFER_COUNT` sit under their own subsystems. The K-FSW options
are five menus, one per repository:

```text
  K-FSW platform             kfsw-platform
  K-FSW communications       kfsw-comms
  K-FSW services             kfsw-services
  K-FSW reusable modules     kfsw-modules, one submenu per module
  K-FSW application          k-fsw/app
```

`K-FSW application` is the first entry at the top; the other four are under
`Modules`, next to the HALs and the Zephyr modules, each one named after the
repository it comes from and the path it was resolved to.

![The K-FSW repositories under the Modules menu](../media/menuconfig-modules.png)

Inside a menu the options are nested the way they depend on each other, so
turning off a service takes its ports, stacks and limits with it. `C` adds the
symbol name to each line, which is what a `.conf` file wants:

![The services menu with symbol names shown](../media/menuconfig-services.png)

`?` on any line answers where the value came from, down to the file and line
that defines it and the menu path that reaches it:

![Symbol information for a single option](../media/menuconfig-symbol.png)

### Keeping what you chose

The chooser writes `build/<target>/zephyr/.config`, which is a build artefact. It
survives an incremental `west build` and reaches `autoconf.h`, so a change can be
tried straight away, but a pristine build regenerates it from the `.conf` files
and the choice is gone. `tools/build.sh` builds with `west build -p auto`, and
`tools/golden.sh` and CI use `always`.

Copy the file first, then compare. `diffconfig -m` prints the difference in
`.conf` format. Here, remote execution was turned on in a build without it:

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

Turning one option on brings its defaults with it. Keep only the lines that
are a decision; the six defaults above are already in Kconfig.

Then put the kept lines where that target or variant is composed: a board file
such as `app/boards/nucleo_l496zg.conf` for everything that target always has,
or a profile in `config/profiles/` for a variant. To find which file sets an
option today, read `build/<target>/zephyr/.config-trace.json`, where every
symbol carries its value and the file and line it came from.

### A composition with profiles

List the available fragments and try CAN with CSP 1 on the L496. The
`+ overlay` label means the profile supplies both software options and
hardware bindings.

```bash
./k-fsw/tools/build.sh --list-profiles
./k-fsw/tools/build.sh nucleo_l496zg --profile nucleo-can --profile csp-v1
west build -t menuconfig -d build/nucleo_l496zg+nucleo-can+csp-v1
```

Each `--profile NAME` appends `config/profiles/NAME.conf` and, when present,
`NAME.overlay` after the files supplied through `KFSW_EXTRA_CONF_FILE` and
`KFSW_EXTRA_DTC_OVERLAY_FILE`. Use each profile once, in the order you want
the fragments applied. The output path includes each profile unless you set
`KFSW_BUILD_DIR` explicitly. Keep one directory per composition to avoid
reusing a cached configuration.

For Linux, pass the same ordered names to the launcher. Each combination
gets its own build and simulated flash under `KFSW_OUTPUT_ROOT`. The first
run builds a missing image. Repeat the build after changing source files.

```bash
./k-fsw/tools/kfsw-linux build --profile linux-temperature
./k-fsw/tools/kfsw-linux run --profile linux-temperature -flash_in_ram
```

Omit `-flash_in_ram` to keep settings across runs. For an existing custom
build, set `KFSW_BUILD_DIR` and omit `--profile`. The launcher requires a
compiled executable in that directory. Use `KFSW_CSP_VERSION=1` for CSP 1
with `kfsw-linux`. Semihosting requires a supported Cortex-M target.

For the two Linux test nodes, set `KFSW_CSP_VERSION=1` on both build and
run commands to select CSP 1. This uses `linux-csp1` and
`tests/linux-node2-csp1` under `KFSW_OUTPUT_ROOT` (default `build`).
Leave the version unset or use `2` for `linux` and `tests/linux-node2`.
An explicit `KFSW_BUILD_DIR` overrides the path for either node.

```bash
KFSW_CSP_VERSION=1 ./k-fsw/tools/kfsw-linux build
KFSW_CSP_VERSION=1 ./k-fsw/tests/build-linux-node2.sh
KFSW_CSP_VERSION=1 ./k-fsw/tools/run-linux.sh --node 1 --uart_stdinout
# In a second terminal
KFSW_CSP_VERSION=1 ./k-fsw/tools/run-linux.sh --node 2 --uart_stdinout
```

The list includes fragments for special compositions. A matching name
does not check board compatibility or enable sysbuild, select a signing key
or set up MCUboot. Follow the update guide for those builds.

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

For a new service, include its fragment from `kfsw-services/Kconfig` in
the intended menu order. Keep the enabling symbol and dependent options
together. The first matching default wins. Run the menu checks from the
workspace root with `.venv/bin/python -B -m unittest discover -s kfsw-services/tests`.

## Devicetree

Use overlays for hardware instances, pins, baud rates, and flash regions.
The NUCLEO UART/KISS profile uses:

```text
Kconfig:     CONFIG_KFSW_CSP_KISS_UART=y
chosen:      kfsw,csp-uart = &usart3
UART:        PD8/PD9, 115200 baud, 8N1
```

`kfsw,storage-partition` selects the storage partition. `kfsw,tmp-disk` selects
the `zephyr,ram-disk` behind `/kfsw/tmp`; the NUCLEO points it at SRAM2 with
`ram-region = <&sram1>`.
`kfsw,lastwords-ram` selects a small region for the reset note. The NUCLEO keeps
its last 32 bytes of SRAM2 for it, so that flight and Golden, which are linked
separately, find the note at the same address. Without it the note stays in
`__noinit` memory of the running image.
Multi-link profiles declare separate named interfaces; see @ref communications.

Inspect `build/<target>/zephyr/zephyr.dts` to confirm the final hardware
description. See the [devicetree guide](https://docs.zephyrproject.org/4.4.0/build/dts/index.html)
and [overlay how-to](https://docs.zephyrproject.org/4.4.0/build/dts/howtos.html).

## Boards and K-FSW targets

| K-FSW target | Zephyr board |
| --- | --- |
| `linux` | `native_sim/native/64` |
| `nucleo_l496zg` | `nucleo_l496zg` |
| `nucleo_f746zg` | `nucleo_f746zg` |
| `frdm_k64f` | `frdm_k64f/mk64f12` |
| `rpi_pico_w` | `rpi_pico/rp2040/w` |

`config/targets/<target>.env` maps the target to its board and tool defaults.
Board configuration and overlays live under `app/boards/`; optional
compositions live under `config/profiles/`.

See @ref targets for supported features and bench results. For new hardware,
start with Zephyr's [board-porting guide](https://docs.zephyrproject.org/4.4.0/hardware/porting/board_porting.html).

## west

`west update` checks out the revisions in `west.yml`.
`west build`, `west flash`, and `west debug` invoke Zephyr's tooling.

Before switching branches or updating Zephyr, follow the patch removal
steps in @ref update_workspace. Keep any local dependency edits separate.

From the workspace root:

```bash
. .venv/bin/activate
west manifest --validate
west update
./k-fsw/tools/zephyr-patch.sh
```

West leaves dependencies on a detached HEAD. See @ref development for
how to work on a dependency branch.

See the [west guide](https://docs.zephyrproject.org/4.4.0/develop/west/index.html).

## Build output

CMake resolves the board, Kconfig, devicetree, and module sources; Ninja
compiles and links the image.

| File under `build/<target>/` | Use |
| --- | --- |
| `zephyr/.config` | Resolved software selection |
| `zephyr/zephyr.dts` | Resolved devices and wiring |
| `zephyr/include/generated/` | Generated configuration headers |
| `compile_commands.json` | Compiler flags, include paths, IntelliSense |
| `zephyr/zephyr.elf` | Symbols and source debugging |

Regenerate these files by rebuilding. See the
[CMake build guide](https://docs.zephyrproject.org/4.4.0/build/cmake/index.html).
