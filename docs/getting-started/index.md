# Getting started<!-- {#getting_started} -->

## Workspace

Create a workspace, build KFSW-Linux and run it. No hardware is needed. West checks out Zephyr
and the four K-FSW libraries next to `k-fsw`.

```text
k-fsw-workspace/                    workspace root
|-- .venv/                          Python environment, including west
|-- .west/                          west metadata
|-- k-fsw/                          manifest and application
|-- kfsw-platform/                  pinned dependency
|-- kfsw-services/                  pinned dependency
|   `-- third_party/libparam/       pinned fork
|-- kfsw-comms/                     pinned dependency
|   `-- third_party/libcsp/         pinned fork
|-- kfsw-modules/                   pinned dependency
|-- zephyr/                         pinned Zephyr tree
|-- modules/                        Zephyr modules
`-- build/                          build output
```

Run the project scripts from the workspace root. They activate `.venv` automatically. Activate
it by hand before running `west`.

## Host requirements

CI uses Ubuntu 24.04 and Python 3.12. Other Linux distributions must meet the Zephyr 4.4.3
requirements.

| Tool | Needed for |
| --- | --- |
| Git, CMake 3.20.5+, Ninja, devicetree compiler, host compiler | Workspace and native build |
| Python 3.12+, `venv`, west, Zephyr Python requirements | Configuration, build and tests |
| Zephyr SDK with `arm-zephyr-eabi` | MCU images |
| Doxygen | HTML manual and API |
| Pandoc and WeasyPrint | PDF manual |
| clang-format and cppcheck | Quality checks |
| Valgrind | Memory checks |
| socat and tmux | Two-node and Robot terminal tests |
| OpenOCD, USB access, serial tools | Flashing, debugging and hardware tests |

On Ubuntu:

```bash
sudo apt install --no-install-recommends \
  git cmake ninja-build gperf ccache dfu-util device-tree-compiler wget \
  python3-dev python3-venv python3-tk xz-utils file make gcc gcc-multilib \
  g++-multilib libsdl2-dev libmagic1
```

On an AArch64 host, leave out `gcc-multilib` and `g++-multilib`.

For MCU images, install a Zephyr SDK that works with Zephyr 4.4.3. Set `ZEPHYR_SDK_INSTALL_DIR`
if Zephyr does not find it. See the Zephyr
[getting started guide](https://docs.zephyrproject.org/4.4.0/develop/getting_started/index.html).

## Create a workspace

In an empty directory, clone the manifest repository:

```bash
mkdir k-fsw-workspace
cd k-fsw-workspace
git clone --branch develop https://github.com/dgonzalez97/k-fsw.git
```

Create the Python environment and install west:

```bash
python3 -m venv .venv
. .venv/bin/activate
python -m pip install --upgrade pip
python -m pip install west
```

Initialize west, check out the pinned revisions and apply the patches:

```bash
west init -l k-fsw
west update
./k-fsw/tools/zephyr-patch.sh
```

Install Zephyr's Python requirements and export its CMake package:

```bash
python -m pip install -r zephyr/scripts/requirements.txt
west zephyr-export
west manifest --validate
```

For Robot tests and Yamcs, initialize the submodules. The application builds without them.

```bash
git -C k-fsw submodule update --init --recursive
```

**Run `zephyr-patch.sh` after every `west update`.** Reapplying it is safe. It fixes NVS and ZMS
error handling that could discard live records, and adds help to Tab completion. CI and release
builds stop if a patch is missing.

## Update a workspace<!-- {#update_workspace} -->

Check for local Zephyr changes first. The upgrade from 4.4.0 to 4.4.3 changes a file that K-FSW
patches.

```bash
cd k-fsw-workspace
. .venv/bin/activate
git -C zephyr status --short
git -C zephyr diff HEAD -- subsys/shell/shell.c subsys/kvss/zms/zms.c subsys/kvss/nvs/nvs.c
```

With no output, skip the next step. Save any other work separately. If the differences are only
K-FSW patches, stash them.

```bash
git -C zephyr stash push -m 'Previous KFSW patches' -- \
    subsys/shell/shell.c subsys/kvss/zms/zms.c subsys/kvss/nvs/nvs.c
git -C zephyr status --short
```

Leave the old patches in the stash. Once `git status` is clean, update and apply the new
patches.

```bash
git -C k-fsw switch develop
git -C k-fsw pull --ff-only
west manifest --validate
west update
./k-fsw/tools/zephyr-patch.sh
./k-fsw/tools/zephyr-patch.sh --check
git -C k-fsw submodule update --init --recursive
```

If `west update` stops at a local edit, repeat the stash step. If a patch conflicts, the helper
names the file. West leaves dependencies on a detached `HEAD`.

## First KFSW-Linux build

```bash
./k-fsw/tools/kfsw-linux build
```

A successful build of the `linux` target (`native_sim/native/64`) creates this executable.

```text
build/linux/zephyr/zephyr.exe
```

The generic command does the same:

```bash
./k-fsw/tools/build.sh linux
```

Builds are incremental (`KFSW_PRISTINE=auto`). If a build fails after a board, toolchain or
module change, force a full reconfigure.

```bash
KFSW_PRISTINE=always ./k-fsw/tools/build.sh linux
```

To change options, edit the Kconfig, `.conf` or overlay and rebuild. Edits to
`build/linux/zephyr/.config` are lost.

## Run KFSW-Linux

```bash
./k-fsw/tools/kfsw-linux run
```

The script builds if needed. Wait for `@READY` and the prompt.

```text
[INFO] K-FSW application starting
...
@BOOT sw=... board=native_sim/native/64 image=application ...
@READY uptime_ms=...

kfsw:~$
```

Try these commands.

```text
kfsw:~$ status
kfsw:~$ version
kfsw:~$ time
kfsw:~$ storage info
kfsw:~$ param listall
kfsw:~$ param get log_level
kfsw:~$ csp info
kfsw:~$ csp routes
```

- `Ctrl-C` stops the node. Saved parameters and FTP files stay for the next run.
- Startup also prints a PTY for CSP. `reboot` can open another one.
- A ping to node 2 needs a second node and a serial bridge. `tests/csp-smoke.sh` sets that up.

## Inspect a build

```bash
grep '^CONFIG_KFSW_' build/linux/zephyr/.config
grep '^CONFIG_BOARD' build/linux/zephyr/.config
```

Browse the options of an existing build.

```bash
west build -t menuconfig -d build/linux
```

![The chooser on a configured build directory](../media/menuconfig-root.png)

The application is the first entry. The four other K-FSW repositories are under `Modules`.
Changes here last only for this build directory. See @ref zephyr_integration to keep one in a
`.conf`.

Other useful files:

```text
build/linux/compile_commands.json
build/linux/zephyr/zephyr.elf
build/linux/zephyr/zephyr.map
```

`version` and `status` print the board the image was built for.

## Build the reference targets

Build both CI targets from clean directories:

```bash
./k-fsw/tools/ci/build.sh
```

Or one at a time:

```bash
./k-fsw/tools/build.sh linux
./k-fsw/tools/build.sh nucleo_l496zg
```

These are the two reference builds. The FRDM and Pico targets build the same way:

```bash
./k-fsw/tools/build.sh frdm_k64f
./k-fsw/tools/build.sh rpi_pico_w
```

See @ref targets for what each profile includes.

## NUCLEO flash, serial and debug

Connect the NUCLEO through its ST-LINK, then build and flash:

```bash
./k-fsw/tools/build.sh nucleo_l496zg
./k-fsw/tools/flash.sh nucleo_l496zg
```

Capture 30 seconds of console output:

```bash
./k-fsw/tools/serial.sh nucleo_l496zg 30
```

Use `/dev/serial/by-id/` paths on a bench:

```bash
KFSW_SERIAL=/dev/serial/by-id/<st-link-device> \
  ./k-fsw/tools/serial.sh nucleo_l496zg 30
```

A terminal program needs 115200 8N1 on this ST-LINK console. The CSP link is on
USART3, see @ref communications.

To debug, start Zephyr's OpenOCD server:

```bash
./k-fsw/tools/debugserver.sh nucleo_l496zg
```

Then, in another terminal:

```bash
./k-fsw/tools/debug.sh nucleo_l496zg
```

`debug.sh` starts GDB through west. VS Code Cortex-Debug can use the same ELF and OpenOCD server.

## Software checks

Run the checks that cover your change:

```bash
./k-fsw/tools/ci/quality.sh
./k-fsw/tools/ci/unit.sh
./k-fsw/tools/ci/integration.sh
./k-fsw/tools/ci/valgrind.sh
./k-fsw/tools/ci/robot.sh
./k-fsw/tools/ci/docs.sh
```

Run the full software sequence:

```bash
./k-fsw/tools/ci/all.sh
```

See @ref testing for focused checks and bench tests.

## Build the documentation

Install Doxygen for the HTML and these packages for the PDF.

```bash
./.venv/bin/pip install -r k-fsw/docs/pdf/requirements.txt
```

Build both:

```bash
./k-fsw/tools/docs/build.sh
./k-fsw/tools/docs/pdf.sh
```

The output is not committed:

```text
build/docs/html/index.html
build/docs/doxygen-warnings.log
build/k-fsw-guide.pdf
```

Serve the HTML from the workspace:

```bash
./k-fsw/tools/docs/serve.sh
```

The HTML includes the C API. The PDF only has the manual.

## Add a module

A module is the code for one device or subsystem. Start from
`kfsw-modules/temperature-sensor-example/`, which runs on KFSW-Linux without hardware. Its
`README.md` lists the files.

### Trace a temperature setting into housekeeping

Run one Linux node with simulated flash in RAM. Saved settings stay untouched.

```bash
./k-fsw/tools/kfsw-linux run --profile linux-temperature -flash_in_ram
```

After a source change, rebuild with
`./k-fsw/tools/kfsw-linux build --profile linux-temperature`. Wait for `@SERVICES ok failures=0`
and `@READY`, then type these commands.

```text
temp status
param table 51
cmd show temp_clear
hk define 0 51:0 51:16 51:24
hk collect 0
hk get 0
```

Expect `die: absent`, because this profile has no physical sensor, and command 64 for
`temp_clear`. Report 0 takes three values from table 51, at decimal offsets. Read the nine
payload bytes most significant byte first.

| Offset | Parameter | Hex bytes | Meaning |
| --- | --- | --- | --- |
| 0 | `temp_mcu_mc` | `80000000` | Reserved invalid reading |
| 16 | `temp_valid` | `00` | Discard this reading |
| 24 | `temp_alarm_mc` | `00014c08` | 85000 m°C, or 85 °C |

Change the alarm threshold to 80 °C, collect another sample, then try one unit above
the allowed maximum of 125000 m°C.

```text
param set temp_alarm_mc 80000
hk collect 0
hk get 0
param set temp_alarm_mc 125001
param get temp_alarm_mc
```

| Check | Expected |
| --- | --- |
| Payload before | `800000000000014c08` |
| Payload after | `800000000000013880`, only the last four bytes change |
| Second write | Fails with `-34` |
| Final read | `temp_alarm_mc = 80000` |

Press `Ctrl-C` to discard the simulated flash. Real samples and alarm crossings need a sensor or
a test fixture.

Stop the simulator, then check the same module over CSP from a second node.

```bash
.venv/bin/python k-fsw/tests/temperature-smoke.py \
  --executable build/linux+linux-temperature/zephyr/zephyr.exe
```

### Copy it

1. Copy the directory to `kfsw-modules/<your-module>/`. Rename the files, the
   `kfsw_temp_example_` prefix and the `KFSW_TEMP_EXAMPLE_` Kconfig symbols.
   `TODO(template)` marks the places that need your hardware.
2. Add the module to `kfsw-modules/Kconfig` (one `source` line) and
   `kfsw-modules/CMakeLists.txt` (one `add_subdirectory_ifdef`).
3. Pick a free parameter table between 50 and 99. Prefix every parameter name with the module's
   short name. **A duplicate table number or name stops every table from registering.**
4. Put the hardware behind the backend file, the `_sensor.c` of the example.
   - The rest of the module must build and run without it, for the unit tests on native_sim.
   - Bind the device in devicetree. Board or SoC-specific support belongs in
     `kfsw-platform/boards/<board>/` with a generic unsupported fallback.
   - Poll the sensor on `kfsw_sensor_workqueue_get()`. Select `KFSW_SENSOR_WORKQUEUE` only with
     the backend enabled.
   - Keep sensor I/O outside cache locks.
5. In `k-fsw`, link the module in `app/CMakeLists.txt`. In `app/src/main.c`, add its
   parameter set to `parameter_sets[]` and its command set to `command_sets[]`, and
   call its `init()` from `stage_setup()`. @ref architecture lists the stages.
6. Copy the example's tests in `kfsw-modules/tests/temperature_sensor_example/` and
   run them:

   ```bash
   west twister -p native_sim/native/64 -T kfsw-modules/tests/<your-module>
   ```

7. Add a profile under `config/profiles/` that turns the module on, as
   `linux-temperature.conf` does.
8. Keep module shell commands inside the module, behind its own `*_SHELL` Kconfig option.
   - The app must compile a shared parent command whenever any child is enabled.
   - Put a file with only shell registration in its own Zephyr library, as the example's
     `CMakeLists.txt` does. Otherwise the commands are missing from `help` without an error.

Modules call the services and the platform (@ref architecture). Code needed by two modules
belongs in a service. @ref data_flow shows how values and commands reach the ground.

### Check it

```bash
./k-fsw/tools/ci/quality.sh
./k-fsw/tools/ci/unit.sh
```

Then build the target board. A module that talks to hardware also needs a bench test
(@ref testing).

## Common problems

### west is not available

Activate the workspace environment:

```bash
. .venv/bin/activate
west --version
```

If `.venv` has no west, install it with that environment's Python.

### A pinned repository is missing

From the workspace root:

```bash
west manifest --validate
west update
./k-fsw/tools/zephyr-patch.sh
```

Do not clone a branch into that directory by hand.

### The MCU toolchain is not found

Check the Zephyr SDK installation and set its path.

```bash
export ZEPHYR_SDK_INSTALL_DIR=/path/to/zephyr-sdk
```

Then build with `KFSW_PRISTINE=always` so CMake picks up the new toolchain.

### A serial device changes name

Export `KFSW_SERIAL`, or the variable the test asks for, with a `/dev/serial/by-id/` path. If it
still fails, check the group permissions and close other terminals on the device.

### A command is missing

Commands depend on Kconfig. Check the target `.conf` and the generated `.config`.
The FRDM image has no CSP, parameter, storage, UART or FTP commands.

### Old state in storage

The Linux runner keeps its flash file between runs. For a clean start, move
`build/linux/kfsw-storage.bin` aside or use the simulator's flash erase options.

## Next

- @ref architecture and @ref zephyr_integration before adding a service or target
- @ref development before changing a dependency
- @ref commands for the shell
