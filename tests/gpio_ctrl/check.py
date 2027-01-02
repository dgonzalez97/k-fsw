"""Exercise the actual Linux shell, PARAM and GPIO emulator together."""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

build = Path(sys.argv[1]).resolve()
settings = (build / '.config').read_text().splitlines()
if not __debug__:
    sys.exit('Run GPIO checks with assertions enabled')
for name in ['BOARD_NATIVE_SIM', 'GPIO_EMUL', 'KFSW_GPIO_CTRL', 'KFSW_GPIO_CTRL_SHELL']:
    assert f'CONFIG_{name}=y' in settings, name
commands = """sim_pins raw
sim_pins up
gpio list
param get gpio_button
param get button_press_count
sim_pins bounce
gpio button
param get gpio_button
param get button_press_count
sim_pins hold
param get button_press_count
sim_pins up
param get button_press_count
sim_pins down
param get button_press_count
button_test status
gpio green on
param get led_green
sim_pins raw
param set gpio_blue 1
gpio blue
sim_pins raw
test led red on
param get gpio_red
sim_pins raw
gpio red blink
gpio button on
gpio missing 1
param set gpio_button 0
param set gpio_blue 2
sim_pins raw
param get button_led_blue
param set button_press_count 99
param get button_press_count
param set button_led_green 0
test led blue off
gpio red 0
sim_pins raw
button_test status
"""
with tempfile.TemporaryDirectory() as work:
    result = subprocess.run(
        [str(build / 'zephyr.exe'), '--uart_stdinout', '--stop_at=4.0', '--no-color',
         f'-flash={work}/flash.bin', '-flash_erase', '-flash_rm'],
        input=commands, capture_output=True, timeout=16, text=True, check=True, cwd=work)
text = re.sub(r'\x1b\[[0-9;]*[a-zA-Z]', '', result.stdout + result.stderr)
print(text, flush=True)
counts = re.findall(r'button_press_count = (\d+)', text)
outputs = re.findall(r'raw GBR (\d \d \d)', text)
assert counts == ['0', '1', '1', '1', '2', '2'], counts
assert text.count('press_count: 2') == 2
assert outputs == ['0 1 0', '1 1 0', '1 0 0', '1 0 1', '1 0 1', '0 1 0'], outputs
for expected in ['button input 0', 'button input 1', 'green output 0', 'blue output 0',
                 'red output 0', 'blue output 1', 'gpio_button = 0', 'gpio_button = 1',
                 'led_green = 1', 'button_led_blue = 1', 'gpio_red = 1',
                 'Expected on, off, 1 or 0', 'button: write refused (-13)',
                 'missing: write refused (-2)', "set: parameter 'gpio_blue' failed (-34)",
                 "set: parameter 'gpio_button' is read-only",
                 "set: parameter 'button_press_count' is read-only", 'debounce_ms: 30']:
    assert expected in text, expected
print('GPIO SIM PASS', counts, outputs)
