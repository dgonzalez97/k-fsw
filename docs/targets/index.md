# Boards and targets<!-- {#targets} -->

## Supported targets

A K-FSW target is a Zephyr board plus the settings in
`config/targets/<target>.env`. Start with `linux`, which needs no hardware.

| Target | Zephyr board | Default composition | Tested |
| --- | --- | --- | --- |
| `linux` | `native_sim/native/64` | Full reference composition, including the journal, HK store, command retry and FWU | Software tests in CI |
| `nucleo_l496zg` | `nucleo_l496zg` | Full MCU composition; shell on the ST-LINK, CSP on USART3 | CI build; boot, storage, UART/KISS, CSP, remote parameters and FTP on the bench |
| `nucleo_f746zg` | `nucleo_f746zg` | CSP node 3 with parameters and commands, no storage | Software build only; not run on the board |
| `frdm_k64f` | `frdm_k64f/mk64f12` | Shell only | Boot and shell on the board |
| `rpi_pico_w` | `rpi_pico/rp2040/w` | Core services; USB shell, UART0 CSP, persistent LittleFS | Software build only; service HIL not run |

The board files are `app/boards/<board>.conf` and `.overlay`. The reference builds are
`linux` and `nucleo_l496zg`. See the example below for a first port.

### Required board transports

Every supported hardware board must carry CSP over both CAN and UART/KISS, in the normal
image and in Golden where there is one. Routes are explicit, with no automatic failover.

| Board | Transport status | Remaining work |
| --- | --- | --- |
| NUCLEO-L496ZG | UART/KISS in the board configuration; CAN from `nucleo-can.conf`. The update images enable both. | Make both links part of the standard composition and acceptance matrix. |
| NUCLEO-F746ZG | The A and Golden images built by `tools/f746-proof.sh` use CAN1 PD0/PD1 at 500 kbit/s and UART/KISS on USART6, route `1 KISS,0/0 CAN`. CAN needs an external transceiver. | Verify both links on A and Golden. Not run on hardware. |
| Pico W | UART/KISS only. The RP2040 has no CAN controller, so a transceiver alone is not enough. | Choose an external CAN controller with a Zephyr driver, record its wiring, check RAM and test both links. |
| FRDM-K64F | Shell only, although the SoC has a CAN peripheral. | Further links are deferred until after 2.0. |

## Identifying a unit

Run `status` or `version` to read the chip's unique ID. The boot marker shows it as
`unit=` and the board table as `board_hw_id`. `csp ident` shows the board target as the
CSP model.

| Chip | ID size |
| --- | --- |
| STM32L496 | 96 bits |
| Kinetis K64 | 128 bits |
| RP2040 | 64 bits |

The [three-board recording](https://github.com/dgonzalez97/k-fsw/blob/develop/docs/media/README.md#identify-three-boards)
uses an earlier bench configuration, with the FRDM on CAN and the Pico on a UHF link. The
default profiles do not include those links.

## KFSW-Linux

```bash
./k-fsw/tools/kfsw-linux build
./k-fsw/tools/kfsw-linux run
```

KFSW-Linux runs the NUCLEO sources on Zephyr's 64-bit native simulator. Use it for
software tests, and measure timing, interrupt load and flash behaviour on the MCU.

The executable is `build/linux/zephyr/zephyr.exe` and its flash is
`build/linux/kfsw-storage.bin`. The shell uses stdin/stdout. This startup line shows the
CSP UART.

```text
uart_1 connected to pseudotty: /dev/pts/...
```

CI also builds a composition without CSP and checks a normal boot and a corrupted snapshot
with Valgrind. `tests/config/linux-node2.conf` configures the second test node.

### Linux boards and ZMQ

Install the host libzmq development package and pkg-config, then build:

```bash
KFSW_EXTRA_CONF_FILE="$PWD/k-fsw/config/profiles/linux-zmq.conf" \
  ./k-fsw/tools/build.sh linux
```

Configure each node's CSP address separately and start a reachable `zmqproxy`.

| **PROVISIONAL** endpoint | Use |
| --- | --- |
| `127.0.0.1:6000` | Node TX |
| `127.0.0.1:7000` | Node RX |

For a remote proxy, override `KFSW_CSP_ZMQ_HOST` and the two
`KFSW_CSP_ZMQ_PROXY_*_PORT` options. The profile route is `0/0 ZMQ`. See the Linux ZMQ
section of @ref communications for configuration and the two-node smoke test.

A 64-bit Linux board, such as a Raspberry Pi Zero 2 W, can build and run this target
natively. Running on that board and cross-building for ARM from x86 have not been
verified.

## NUCLEO-L496ZG

The image carries:

- Storage, local and remote parameters, persistence, CSP over UART/KISS and FTP
- Commands, events, housekeeping, beacons, log history, remote logs and last words
- Remote execution, file based operations, limits and the resource monitor
- The ground watchdog, the hardware watchdog and health

Flash is split into a 960 KiB application partition and a 64 KiB LittleFS partition.

| Connection | Hardware | Use |
| --- | --- | --- |
| Debug console | ST-LINK virtual COM, LPUART1 | Shell, logs and boot markers |
| CSP link | USART3, PD8 TX and PD9 RX | 115200 8N1 KISS |

CSP reception is interrupt driven. The NUCLEO is node 2 and sends traffic for every
other node to the KISS interface.

### Named GPIO

Build the opt-in NUCLEO-L496ZG profile from the west root.

```bash
./k-fsw/tools/build.sh nucleo_l496zg --profile nucleo-button-test
```

The overlay selects `kfsw,gpio-ctrl`. Each child names a line and supplies
a source, mode and stable PARAM offset. For example, LD1 uses this entry.

```dts
green {
    source = <&green_led_1>;
    mode = "output-inactive";
    param-offset = <1>;
};
```

On a board running the profile, use `gpio green on` to light LD1,
`param get gpio_green` to read 1 and `gpio green off` to switch it off.
Table 68 offsets 0–3 are USER, LD1, LD2 and LD3. USER has a 30 ms debounce.
Table 67 retains the button and LED interface. The
[SRAM test](https://github.com/dgonzalez97/k-fsw/tree/develop/tests/boards/nucleo_l496zg/gpio_ctrl)
checks the pins without flashing the application.

### Wall clock

`csp clock set <seconds>` sets wall time in the RTC (`CONFIG_RTC` and the `kfsw,rtc`
chosen node). A reset does not clear the RTC counter. The board devicetree clocks the
RTC from the LSI. Without an RTC, setting and reading the wall clock returns
`-ENOTSUP`.

`config/profiles/nucleo-clock.conf` and `nucleo-clock.overlay` add Zephyr's counter and
POSIX clock APIs. No test or tool uses them.

### Last words

To see why the node went down, run `param get last_reason`, then read `last_detail` and
`last_uptime_ms`. The note survives a restart and is cleared once reported.

### MCUboot

The default image runs without a bootloader. To include MCUboot, set `KFSW_SYSBUILD=1` and
name the signing key. When the variable is unset or `0`, the build script passes
`--no-sysbuild`.

```bash
P="$PWD/k-fsw/config/profiles"
KFSW_SYSBUILD=1 \
KFSW_MCUBOOT_KEY="$HOME/.config/kfsw/mcuboot-signing-key.pem" \
KFSW_EXTRA_CONF_FILE="$P/nucleo-mcuboot.conf" \
KFSW_EXTRA_DTC_OVERLAY_FILE="$P/nucleo-mcuboot-flash.overlay;$P/nucleo-mcuboot.overlay" \
KFSW_MCUBOOT_DTC_OVERLAY_FILE="$P/nucleo-mcuboot-flash.overlay" \
  ./k-fsw/tools/build.sh nucleo_l496zg
```

`nucleo-mcuboot.conf` turns the bootloader on. The two overlays lay out its flash.

| Partition | Address | Size |
| --- | --- | --- |
| `boot_partition` | `0x000000` | 64 KiB |
| `slot0_partition` | `0x010000` | 352 KiB |
| `slot1_partition` | `0x068000` | 352 KiB |
| `kfsw_golden_partition` | `0x0C0000` | 188 KiB, recovery image |
| `kfsw_boot_budget_partition` | `0x0EF000` | 4 KiB, early boot budget |
| `kfsw_storage_partition` | `0x0F0000` | 64 KiB |

The bootloader and the application use the same flash map overlay. Storage stays at
`0xF0000`, so an existing filesystem survives the move to MCUboot.

`tools/golden.sh` builds the executable Golden image with `nucleo-golden.conf` and
`nucleo-golden.overlay`. It provides CSP, parameters, commands, FWU lite and startup
supervision.

1. MCUboot completes swaps/reverts and counts each primary start.
2. At zero budget or with an invalid primary, it validates and executes Golden in
   place. The flight image remains in slot0.
3. Golden stays latched until a ground refill or activation and never confirms slot0.

`golden_enter` requests entry by setting the budget to zero and rebooting.
@ref firmware_update has the acceptance procedure.

#### Signing

Keep the private signing key outside the repository. `tools/build.sh` refuses a sysbuild
build without `KFSW_MCUBOOT_KEY`. The build signs the application with that key and puts
the public half in the bootloader.

**Warning.** Anyone can sign with MCUboot's development key. The build uses it only when
`KFSW_MCUBOOT_KEY` names it, as CI does.

Put bootloader settings in `app/sysbuild.conf` as `SB_CONFIG_*` symbols. Sysbuild
overrides settings placed in a fragment on the bootloader image.

### Watchdog<!-- {#watchdog} -->

| Stage | Timeout | Coverage |
| --- | --- | --- |
| Application, default image | 8000 ms | Armed at the top of `main()`, before the flash and filesystem work. Covers a hang before the first ground contact. |
| Bootloader, MCUboot profile | 30 s (`app/sysbuild/mcuboot.conf`) | Starts the same watchdog earlier. Resets on a hang in driver initialisation or an image that never reaches `main()`. An unconfirmed trial is reverted. |

- The STM32 independent watchdog cannot be disarmed once started.
- Every application booted by this bootloader must arm and feed the watchdog within
  30 s. The IWDG maximum is 32.768 s, from a 12-bit reload at LSI/256.
- The overlay binds it through `kfsw,watchdog`. The board's `watchdog0` alias is the
  window watchdog, which resets when fed too early and has a much shorter timeout.
- `nucleo-mcuboot-flash.overlay` points the bootloader's `watchdog0` at the
  independent watchdog.

### Build, flash and console

```bash
./k-fsw/tools/build.sh nucleo_l496zg
./k-fsw/tools/flash.sh nucleo_l496zg
./k-fsw/tools/serial.sh nucleo_l496zg 30
```

Use a stable serial path if the default device is wrong:

```bash
KFSW_SERIAL=/dev/serial/by-id/<st-link-device> \
  ./k-fsw/tools/serial.sh nucleo_l496zg 30
```

To debug, start the server in one terminal and the client in another:

```bash
./k-fsw/tools/debugserver.sh nucleo_l496zg
./k-fsw/tools/debug.sh nucleo_l496zg
```

The scripts build first when the ELF is missing.

### Hardware tests

| Test | Checks |
| --- | --- |
| Boot | ST-LINK presence, build, flash, console capture, `@BOOT` and `@READY` |
| UART/KISS, with an FTDI cable and a KFSW-Linux peer | Ping, `comms uart test`, storage, a remote parameter, 4 KiB and 16 KiB transfers and the KISS counters |

See @ref communications. The radio bench profile,
`testbench/profiles/nucleo-testbench.conf` and its overlay, sets USART3 to 57600 baud
for the Holybro radio.

## FRDM-K64F

```bash
./k-fsw/tools/build.sh frdm_k64f
KFSW_SERIAL=/dev/serial/by-id/<frdm-console> \
  ./k-fsw/tests/hil/shell-smoke.sh frdm_k64f
```

The test builds, flashes, waits for `kfsw:~$` and runs `status`, `version` and `help`.

The `frdm_k64f` target maps to `frdm_k64f/mk64f12` and uses the OpenSDA serial console
and the OpenOCD runner. CSP, parameters, persistence, FTP, storage and the filesystem
are disabled.

## NUCLEO-F746ZG Golden prototype

**None of this has run on an F746.** The default composition
(`app/boards/nucleo_f746zg.conf`) is a CSP node without storage. The opt-in recovery
compositions use MCUboot's firmware loader mode with the map in
`f746-recovery-flash.overlay`.

| Region | Flash offset range, half open | Size |
| --- | --- | --- |
| MCUboot | `[0x00000, 0x10000)` | 64 KiB |
| Permanent executable Golden (`image-1`) | `[0x10000, 0x40000)` | 192 KiB |
| Running A (`image-0`) | `[0x40000, 0x80000)` | 256 KiB |
| File region (`storage`) | `[0x80000, 0x100000)` | 512 KiB |

Flash is mapped at `0x08000000`. Each image links at its own region, MCUboot header
included. There is no B update slot and no rollback to a previous A.

**Warning.** Do not enable the L4 swap path on this map. Its erase and trailer region
would overlap the running A.

| Profile | Adds |
| --- | --- |
| `f746-uart.conf`, `f746-can.conf`, `f746-minimal.conf` | Image A: node 3, both CSP links, PARAM and the command service, no shell, no storage |
| `f746-golden.conf` | Golden on top of A's profiles: CSP and PARAM, commands and shell off |
| `f746-golden-upload.conf` | FTP and lite write A from Golden, physical slot readback and CSP reboot commands; destructive Golden and swap services disabled |
| `f746-zms-storage.conf` and `.overlay` | LittleFS over the shared ZMS disk; A persists parameters and Golden disables parameter persistence |
| `f746-boot-budget.conf`, `f746-boot-mode.overlay` | Shared durable budget and retained boot-mode reservation for MCUboot, A and Golden |
| `f746-boot-budget-app.conf` | Stable-run refill in A; fatal-error and commanded reboots use the existing application handler |

UART/KISS runs on USART6, PG14 TX and PG9 RX, at 115200 8N1. USART3 is the ST-LINK
console. CAN is the default route.

`f746-mcuboot.conf` validates both images on every boot with `BOOT_VALIDATE_SLOT0`,
which the pinned `boot/zephyr/firmware_loader.c` applies to both.

| Condition | Boot result |
| --- | --- |
| Invalid A | Golden (`BOOT_FIRMWARE_LOADER_NO_APPLICATION`) |
| User button PC13, active high, held at reset (`mcuboot-button0`) | Golden |
| Forced entry with invalid Golden | Bootloader still tries A |
| Exhausted budget | Platform hook sets MCUboot boot mode and reboots into Golden |
| Consumed request with invalid Golden | Keeps valid A without another reset on that boot |

- The platform hook consumes a durable attempt before each A launch.
- The retained byte occupies the last 256 bytes of SRAM1, excluded from kernel RAM in
  every image.
- **Warning.** No watchdog is armed in this F746 composition. A scheduler hang requires an
  external reset.

@ref firmware_update describes the upload into A.

Build A and the Golden recovery image and check them offline from the `k-fsw` directory.

```bash
# KFSW_MCUBOOT_KEY defaults to ~/.config/kfsw/mcuboot-signing-key.pem.
./tools/f746-proof.sh build "$PWD/build/f746-proof"
./tools/f746-proof.sh check "$PWD/build/f746-proof"
python3 tests/f746-proof-test.py
```

The tool never flashes a board. The checker rejects these faults.

- A wrong flash map, entry address, signed length or header, or an oversized image
- A SHA-256 TLV (type `0x10`) that differs from the hash of the MCUboot header and
  payload, or a bad ECDSA signature
- A wrong boot mode, missing validation, or a load segment over the retained
  reservation

`check` needs Python's `cryptography` package and the pinned Zephyr devicetree sources.
**Only use `edt.pickle` files generated locally.**

| Software command | F746 check |
| --- | --- |
| `tools/ci/golden.py`, part of `tools/ci/all.sh` | Builds Golden with the upload profile and checks that it fits `slot1_partition` |
| `tools/ci/quality.sh` | Synthetic `f746-proof-test.py` cases |
| `tools/ci/all.sh --suite board` | Real offline build when a signing key is readable |

None of these checks touches hardware. A physical trial must cover the following.

- Valid-A selection, exhausted-budget entry, invalid-A fallback and button entry
- Invalid Golden with valid A, and wrong-key refusal
- Repeated Golden resets and refill exit
- Interrupted FTP and lite uploads, with Golden bytes verified unchanged
- Records of reset causes, boot budget/entry evidence, both transport routes/counters,
  signed-image hashes, storage latency and usable capacity

## Raspberry Pi Pico W

Only the USB shell has run on a Pico. The service composition has been built and its HIL is
NOT RUN. The `rpi_pico_w` default image carries the following.

- Local and CSP parameters with persistence, table files and FTP
- The command service with retry, events and the journal
- HK collection, sample files and beacons, which stay off until a report has an interval
- Log history, remote logs, last words, remote execution and file based operations
- Limits, the resource monitor, the ground watchdog, the hardware watchdog and health

The USB CDC ACM console is separate from CSP, and the shell waits for DTR. UART0 uses the
board's `uart0_default` pinctrl at 115200 8N1 without flow control. The Pico is CSP 2
node 3, with route `0/0 KISS`.

| Connection | Pico W header | Peer connection |
| --- | --- | --- |
| CSP UART0 TX | GP0, physical pin 1 | 3.3 V UART RX |
| CSP UART0 RX | GP1, physical pin 2 | 3.3 V UART TX |
| Common ground | GND, physical pin 3 | UART GND |
| Debug shell | USB CDC ACM | Host USB terminal with DTR |

### Flash and RAM

The board has 2 MiB of external XIP flash at `0x10000000`. Offsets are relative to that
address. Ranges are half open.

| Region | Offset range | Size |
| --- | --- | --- |
| RP2040 boot2 | `[0x000000, 0x000100)` | 256 B |
| Application `code_partition` | `[0x000100, 0x1c0000)` | `0x1bff00` B (1,834,752 B) |
| Persistent LittleFS | `[0x1c0000, 0x200000)` | 256 KiB |

The overlay shrinks the board's code partition and leaves boot2 intact.
`CONFIG_USE_DT_CODE_PARTITION=y` links the application at offset `0x100` with a load size
of `0x1bff00`. Storage is aligned to the 4096 B erase sectors.

**Warning.** Flash writes run with interrupts locked, which can delay UART reception and
watchdog feeds. The delay is unmeasured.

| Media at `/kfsw` | Mount result |
| --- | --- |
| Erased | Formatted |
| Existing | Mounted as it is |
| Corrupt and not erased | Refused |

Parameter snapshots, the journal, HK files and FTP share the 256 KiB.

| RAM use | Size |
| --- | --- |
| Total SRAM | 264 KiB |
| `/kfsw/tmp` RAM disk, formatted at every boot | 16 KiB (32 sectors of 512 bytes) |
| Main stack | 2,048 bytes |
| Local shell, remote shell and remote execution server stacks | 3,072 bytes each |

This configuration leaves little free RAM. Check the linker's `RAM` total and Zephyr's
`ram_report` before enabling more features.

The watchdog has an 8000 ms timeout and is armed at the top of `main()`. The RP2040 driver
allows about 8388 ms at most because of erratum RP2040-E1. Health checks every 500 ms with
a 4000 ms application deadline. The RP2040 RTC backs the CSP clock. Its behaviour across a
reset or power loss is unchecked.

### Scope and verification

- MCUboot, FWU, golden recovery and scrub are not available. The layout reserves no
  bootloader, secondary or golden partition.
- The STM32 supply-voltage last words detector does not exist on the RP2040.
- CAN, radio crypto, Wi-Fi and the example device modules are not composed.
- Float parameters are off, as on the reference boards.

Physical acceptance needs:

1. USB shell and boot markers.
2. Storage write, reset and read. Parameter save, reset and restore.
3. CSP ping in both directions, the effective routes and remote PARAM.
4. FTP integrity, full-volume refusal, and HK and log reads.
5. Remote execution allowlist refusal, and FBO and limits actions.
6. Watchdog recovery.
7. UART error and drop counters recorded while flash is being written.
8. A corrupt, non-erased filesystem left unformatted.

Build it with its reports from the `k-fsw` directory:

```bash
export KFSW_OUTPUT_ROOT="$PWD/build/pico-services"
KFSW_PRISTINE=always ./tools/build.sh rpi_pico_w
west build -d "$KFSW_OUTPUT_ROOT/rpi_pico_w" -t ram_report
west build -d "$KFSW_OUTPUT_ROOT/rpi_pico_w" -t rom_report
```

`tests/hil/shell-smoke.sh rpi_pico_w` checks shell bring-up only, through the UF2 runner
and a stable USB serial path. With `KFSW_FLASH=0` it skips flashing for a UF2 copied by
hand. The NUCLEO service tests have no Pico flash or USB console support.

## Shell test and target files

`tests/hil/shell-smoke.sh` reads the build target, USB IDs, runner,
console settings and expected prompt from the board's `.env` file.
Check the selected device before enabling a flash.

![The shell test builds the target, optionally flashes it, then checks status, version and help on the console.](../media/port-shell.svg)

## Adding a target

Try a shell on an NXP FRDM-K64F with a new target name. From the west
workspace, create a file only if the name is free.

```bash
( set -C; echo 'ZEPHYR_BOARD=frdm_k64f/mk64f12' > k-fsw/config/targets/student.env )
./k-fsw/tools/build.sh --list-targets
./k-fsw/tools/build.sh student
```

For a different Zephyr board, change the ID in `student.env` and copy
`app/boards/frdm_k64f.conf` to the new board name. Check the build log to
verify which files Zephyr loaded. Inspect `build/student/zephyr/.config`
and `zephyr.dts` before using a probe.

- **Features** go in the board's `.conf`. Optional defaults go in
  `app/boards/<board>.Kconfig`.
- **Wiring** goes in the overlay. Use separate UARTs for CSP and the shell.
- **Storage and recovery** need a flash layout for the actual chip.
  Check the runner, erase geometry and RAM budget.
- **Tests** start with Linux for shared code. Test each enabled device
  separately on the new board.

The L496 board files are optional for Linux and FRDM builds.
`config/default-target` sets the target used when no name is supplied.
Reference CI jobs and recovery profiles still select specific boards.
