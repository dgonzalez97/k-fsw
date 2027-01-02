# NUCLEO-L496ZG GPIO check

Use an idle, dedicated board with standard USER and LD1–LD3 wiring, no
external loads, OpenOCD, pyserial and the west environment. Record the
installed image and `golden attempts` first. The final reset spends a boot
attempt. Check the recovery budget before running, especially on repeated runs.

From the west root, set `KFSW_DEBUG_SERIAL` to the ST-Link console under
`/dev/serial/by-id/` and `KFSW_L496_STLINK` to its matching probe serial.

```bash
./k-fsw/tests/boards/nucleo_l496zg/gpio_ctrl/run.sh
```

OpenOCD loads and verifies the test in SRAM. The fixture samples USER,
rejects writes to it and unknown names, switches each LED on through the
shell and off through PARAM, and checks all three raw pin levels including
after invalid writes. Look for `GPIO HIL PASS (0)`, then verify the original
image and restore the recorded boot budget. No firmware is flashed.

This checks electrical levels at the MCU. Use the
[manual test](../../../hil/button-test/README.md) to observe LED light and
record physical button gestures.
