# Add a Zephyr board

Start with a working Zephyr board and a shell. The [FRDM-K64F configuration](frdm_k64f.conf)
is a small NXP example. The [Linux configuration](native_sim_native_64.conf)
runs the services without a physical board.

| File | Choose |
| --- | --- |
| `config/targets/<target>.env` | A short target name and the exact Zephyr board identifier |
| `app/boards/<board>.conf` | Kconfig features the board can run |
| `app/boards/<board>.overlay` | Optional UARTs, CAN, GPIO aliases and flash partitions |
| `app/boards/<board>.Kconfig` | Optional defaults shared by variants of the base board |

![Kconfig selects features while devicetree maps the devices and pins used in a build.](../../docs/media/board-build.svg)

## Build a first image

From the west workspace, give the existing NXP board a new target name.
Use a fresh name so the command cannot overwrite an existing target.

```bash
( set -C; echo 'ZEPHYR_BOARD=frdm_k64f/mk64f12' > k-fsw/config/targets/student.env )
./k-fsw/tools/build.sh --list-targets
./k-fsw/tools/build.sh student
```

For another board, find its ID with `west boards`. Change `ZEPHYR_BOARD`
in the new file and copy `frdm_k64f.conf` to the board's Zephyr configuration
name. Check the build log for the merged file. Qualified targets can use a
variant suffix, as in `native_sim_native_64.conf`. Inspect
`build/student/zephyr/.config` and `zephyr.dts` before connecting hardware.

## Add one device at a time

1. Set the console and runner for your board. Keep local device paths and
   probe IDs out of Git.
2. Select a separate UART for KISS. Check the CAN controller, transceiver
   and wiring before enabling CAN.
3. Size flash partitions for the actual erase geometry. Enable storage,
   MCUboot and Golden only after checking the boot layout and RAM use.
4. Run the [software tests](../../tests/README.md) first. Use a
   [bench profile](../../testbench/README.md) for hardware checks.

The L496 files are optional for a Linux or FRDM build. To change the
no-argument target, edit [config/default-target](../../config/default-target).
The reference CI jobs, recovery images and bench profiles still select
specific boards. See [board support](../../docs/targets/index.md).
