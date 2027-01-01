# Getting started<!-- {#getting_started} -->

<!-- [TOC] -->

## Workspace

The `k-fsw` repository contains the application and its west manifest.
West checks out Zephyr and the four K-FSW libraries alongside it.
The commands in this manual use the following workspace layout.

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

Run the project scripts from the workspace root. They activate `.venv`
automatically. To run west directly, activate the environment first or
use `.venv/bin/west`.

## Host requirements

CI uses Ubuntu 24.04 and Python 3.12. Other Linux distributions work if they
meet the Zephyr 4.4.3 requirements.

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

Follow the Zephyr
[getting started guide](https://docs.zephyrproject.org/4.4.0/develop/getting_started/index.html)
for the host packages and the SDK. On Ubuntu:

```bash
sudo apt install --no-install-recommends \
  git cmake ninja-build gperf ccache dfu-util device-tree-compiler wget \
  python3-dev python3-venv python3-tk xz-utils file make gcc gcc-multilib \
  g++-multilib libsdl2-dev libmagic1
```

On an AArch64 host, leave out `gcc-multilib` and `g++-multilib`. Install a
Zephyr SDK that works with Zephyr 4.4.3, either where Zephyr finds it or with
`ZEPHYR_SDK_INSTALL_DIR` set.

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

Initialize west from the local manifest and check out the pinned revisions:

```bash
west init -l k-fsw
west update
./k-fsw/tools/zephyr-patch.sh
```

`zephyr-patch.sh` applies three changes from `k-fsw/patches/zephyr/`.
The shell lists each Tab completion with its help. NVS and ZMS return
sector-close errors before garbage collection can discard live records.
Run the helper after every `west update`. Reapplying it is safe.

The build checks the selected storage source but never changes it.
`tools/ci/all.sh` and `tools/release.py` run the helper with `--check`
and stop if a patch is missing or conflicts.

Install Zephyr's Python requirements and export its CMake package:

```bash
python -m pip install -r zephyr/scripts/requirements.txt
west zephyr-export
west manifest --validate
```

Initialize the submodules:

```bash
git -C k-fsw submodule update --init --recursive
```

The submodules are the Robot terminal runner and the Yamcs configuration. The
application build doesn't need them.

## Update a workspace<!-- {#update_workspace} -->

Check the local patches before moving to a new Zephyr revision. The upgrade
from 4.4.0 to 4.4.3 changes the ZMS source that KFSW patches.

```bash
cd k-fsw-workspace
. .venv/bin/activate
git -C zephyr status --short
git -C zephyr diff HEAD -- subsys/shell/shell.c subsys/kvss/zms/zms.c subsys/kvss/nvs/nvs.c
```

Save your own work separately. If the differences are only KFSW
patches, set them aside before updating. This also works if you pulled
the new manifest and `west update` stopped at a local edit. Skip this
step for a clean Zephyr tree.

```bash
git -C zephyr stash push -m 'Previous KFSW patches' -- \
    subsys/shell/shell.c subsys/kvss/zms/zms.c subsys/kvss/nvs/nvs.c
git -C zephyr status --short
```

Leave the old patches in the stash. Once Zephyr is clean, update the
manifest, refresh the dependencies and apply the new patches. If a previous `west update` stopped at a local edit, rerun it here.

```bash
git -C k-fsw switch main
git -C k-fsw pull --ff-only
west manifest --validate
west update
./k-fsw/tools/zephyr-patch.sh
./k-fsw/tools/zephyr-patch.sh --check
git -C k-fsw submodule update --init --recursive
```

West checks out dependencies at the manifest revisions on a detached
`HEAD`. The patch helper accepts a pristine or already patched tree and
names any conflicting source file.

## First KFSW-Linux build

```bash
./k-fsw/tools/kfsw-linux build
```

This builds the `linux` target (`native_sim/native/64`) into `build/linux/`.
The executable is:

```text
build/linux/zephyr/zephyr.exe
```

The generic command does the same:

```bash
./k-fsw/tools/build.sh linux
```

The script prints the target, board, output directory and pristine mode before
calling `west build`. Normal builds are incremental (`KFSW_PRISTINE=auto`).
After changing the board, toolchain or modules, force a full reconfigure:

```bash
KFSW_PRISTINE=always ./k-fsw/tools/build.sh linux
```

Don't edit `build/linux/zephyr/.config` by hand; change the Kconfig, `.conf` or
overlay and rebuild.

## Run KFSW-Linux

```bash
./k-fsw/tools/kfsw-linux run
```

The script builds if needed and starts the executable with a persistent flash
file. Startup looks like:

```text
[INFO] K-FSW application starting
...
@BOOT sw=... board=native_sim/native/64 image=application ...
@READY uptime_ms=...

kfsw:~$
```

The native UART driver also prints a PTY for CSP. Keep using the current
terminal for the shell. A `reboot` restarts the program, which can open another
PTY, so look at the new line before you connect to it again.

After `@READY`, try:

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

Node 1 can't ping node 2 until a peer and a serial bridge are running.
`tests/csp-smoke.sh` and the Robot terminal suite set that up.

Press `Ctrl-C` to stop the node. The flash file is kept, so saved parameters
and FTP files are still there on the next run.

## Inspect a build

To see what a build was configured with:

```bash
grep '^CONFIG_KFSW_' build/linux/zephyr/.config
grep '^CONFIG_BOARD' build/linux/zephyr/.config
```

To browse the options instead of the result, open the terminal chooser on a
build directory that has already been built:

```bash
west build -t menuconfig -d build/linux
```

![The chooser on a configured build directory](../media/menuconfig-root.png)

It covers every option the build knows, K-FSW's and Zephyr's: this
application is the first entry, and the four other K-FSW repositories are under
`Modules`. What the chooser writes is a build artefact; @ref zephyr_integration
says how to keep a choice in a `.conf`.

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

CI builds only these two. The FRDM and Pico targets build the same way:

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

A terminal program needs 115200 8N1. This is the ST-LINK console; the CSP link
is on USART3, see @ref communications.

To debug with Zephyr's OpenOCD runner, start the server:

```bash
./k-fsw/tools/debugserver.sh nucleo_l496zg
```

Then, in another terminal:

```bash
./k-fsw/tools/debug.sh nucleo_l496zg
```

`debug.sh` starts GDB through west. A VS Code Cortex-Debug configuration can use
the same ELF and OpenOCD server instead.

## Software checks

While working, run the checks that cover your change:

```bash
./k-fsw/tools/ci/quality.sh
./k-fsw/tools/ci/unit.sh
./k-fsw/tools/ci/integration.sh
./k-fsw/tools/ci/valgrind.sh
./k-fsw/tools/ci/robot.sh
./k-fsw/tools/ci/docs.sh
```

To run the full software sequence:

```bash
./k-fsw/tools/ci/all.sh
```

See @ref testing for focused checks and bench tests.

## Build the documentation

Install Doxygen for the HTML and the PDF dependencies in the workspace
environment:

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

The HTML includes the C API; the PDF only has the manual.

## Add a module

A module is the code for one device or subsystem. Start from the temperature
example in `kfsw-modules/temperature-sensor-example/`: it runs on KFSW-Linux
without hardware and has a parameter table, a command, a shell group and
events. Its `README.md` lists the files.

### Trace a temperature setting into housekeeping

Use one Linux node to check that the module and ground teams agree on
the field order, units and representation of an absent sensor. From the
workspace root, build the example in its own directory. Run with simulated
flash in RAM so this exercise leaves saved settings and reports untouched.

```bash
./k-fsw/tools/kfsw-linux run --profile linux-temperature -flash_in_ram
```

The launcher builds a missing image once. Run
`./k-fsw/tools/kfsw-linux build --profile linux-temperature` to rebuild it
after a source change. Wait for `@SERVICES ok failures=0` and `@READY`
before entering these commands at the node prompt.

```text
temp status
param table 51
cmd show temp_clear
hk define 0 51:0 51:16 51:24
hk collect 0
hk get 0
```

Expect `die: absent`. This profile has no physical sensor. `cmd show`
checks that `temp_clear` is registered as command 64 without running it.
Report 0 takes three values from table 51. The offsets in `hk define`
are decimal. Read the nine payload bytes in order, most significant byte first.

| Offset | Parameter | Hex bytes | Meaning |
| --- | --- | --- | --- |
| 0 | `temp_mcu_mc` | `80000000` | Reserved invalid reading |
| 16 | `temp_valid` | `00` | Discard this reading |
| 24 | `temp_alarm_mc` | `00014c08` | 85000 m°C, or 85 °C |

Change the alarm threshold to 80 °C, collect another sample, then try
one unit above the allowed maximum of 125000 m°C.

```text
param set temp_alarm_mc 80000
hk collect 0
hk get 0
param set temp_alarm_mc 125001
param get temp_alarm_mc
```

The payload should change from `800000000000014c08` to
`800000000000013880`. Only the last four bytes change. The second write
should fail with `-34` and the final read should show `temp_alarm_mc = 80000`.
Press `Ctrl-C` to discard the simulated flash. Checking real samples and
alarm crossings still requires a sensor or a test fixture.

To test the payload interface from a second node, stop the simulator.
The following check starts a fresh process with its own flash, sends
`temp_clear` over CSP with and without an extra argument, and verifies the
alarm threshold and report after each reply.

```bash
.venv/bin/python k-fsw/tests/temperature-smoke.py \
  --executable build/linux+linux-temperature/zephyr/zephyr.exe
```

### Copy it

1. Copy the directory to `kfsw-modules/<your-module>/` and rename the files,
   the `kfsw_temp_example_` prefix and the `KFSW_TEMP_EXAMPLE_` Kconfig
   symbols to your module's name. The places that need your hardware are
   marked `TODO(template)`.
2. Add the module to `kfsw-modules/Kconfig` (one `source` line) and
   `kfsw-modules/CMakeLists.txt` (one `add_subdirectory_ifdef`).
3. Pick a free parameter table between 50 and 99. Table numbers and parameter
   names must be unique on a node, and a duplicate stops every table from
   registering at startup. Prefix every parameter name with the module's short
   name.
4. Put the hardware behind the backend file, the `_sensor.c` of the example.
   The rest of the module must build and run without it, so the unit tests
   can run on native_sim. Bind the device in devicetree, never by board name.
   Board or SoC-specific platform support belongs in
   `kfsw-platform/boards/<board>/` with a generic unsupported fallback.
   Use `kfsw_sensor_workqueue_get()` for sensor polling by default. Select
   `KFSW_SENSOR_WORKQUEUE` only with the backend enabled; provide a private
   queue option with default `n` for measured isolation needs. Keep sensor I/O
   outside cache locks so readers remain available when a conversion blocks.
5. In `k-fsw`, link the module in `app/CMakeLists.txt`, add its parameter set
   to `parameter_sets[]` and its command set to `command_sets[]` in
   `app/src/main.c`, and call its `init()` from `stage_setup()` there, the
   setup stage of start-up.
   @ref architecture lists the stages.
6. Copy the example's tests in `kfsw-modules/tests/temperature_sensor_example/`
   and run them:

   ```bash
   west twister -p native_sim/native/64 -T kfsw-modules/tests/<your-module>
   ```

7. Add a profile under `config/profiles/` that turns the module on, as
   `linux-temperature.conf` does, so it can be built and checked without
   changing the reference compositions.
8. Keep module shell commands inside the module, behind its own `*_SHELL`
   Kconfig option. If a shared parent command is needed, the app must compile
   it whenever any child is enabled, including UHF without CSP. Put a file
   containing only shell registration in a Zephyr library of its own, as the
   example's `CMakeLists.txt` does. A shell group is reached
   only through a linker section, so an archive member that holds nothing else
   is never linked and the commands are missing from `help` without an error.
   Zephyr links its own libraries whole.

A module calls the services and the platform, never the other way round
(@ref architecture). If two modules need the same mechanism, it belongs in a
service. @ref data_flow shows how the module's values and commands reach the
ground.

### Check it

```bash
./k-fsw/tools/ci/quality.sh
./k-fsw/tools/ci/unit.sh
```

Then build the target board. A module that talks to hardware also needs a
bench test; @ref testing describes the existing fixtures.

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

Check the Zephyr SDK installation and set, for example:

```bash
export ZEPHYR_SDK_INSTALL_DIR=/path/to/zephyr-sdk
```

Then build with `KFSW_PRISTINE=always` so CMake picks up the new toolchain.

### A serial device changes name

Use a `/dev/serial/by-id/` path and export `KFSW_SERIAL`, or the variable the
test asks for. Check the group permissions and that no other terminal has the
device open.

### A command is missing

Commands depend on Kconfig. Check the target `.conf` and the generated
`.config`. The FRDM image has no CSP, parameter, storage, UART or FTP
commands.

### Old state in storage

The Linux runner keeps its flash file between runs; tests use their own files.
For a clean start, move `build/linux/kfsw-storage.bin` aside or use the
simulator's flash erase options.

## Next

Read @ref architecture and @ref zephyr_integration before adding a service or
target, @ref development before changing a dependency, and @ref commands for
the shell.
