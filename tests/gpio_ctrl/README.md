# Linux GPIO smoke test

Run `./k-fsw/tests/gpio_ctrl/run.sh` from the west root in the active
Zephyr environment. The script boots K-FSW twice with the same commands.
Only the pin map changes. It checks bounced and held input, release and a
second press, raw LED levels, rejected writes and table 67 compatibility.

Only this native_sim fixture links the `sim_pins` command.
`./k-fsw/tests/button-test-smoke.sh` covers the default disabled image and
the original software-only profile.
