#!/usr/bin/env python3
"""Run the L496 GPIO test from SRAM with the fixture locked and probe selected."""

import argparse
import fcntl
import os
from pathlib import Path
import re
import struct
import subprocess
import time

import serial

BASE = 0x20000000
END = BASE + 256 * 1024


def run(build, console, probe):
    image = (build / 'zephyr.bin').read_bytes()
    sp, start = struct.unpack_from('<II', image)
    if not (8 <= len(image) <= END - BASE - 0x8000 and BASE < sp <= END and sp % 8 == 0
            and BASE < start < BASE + len(image) and start & 1):
        raise ValueError('Expected an L496 SRAM image and vector table')
    if 'CONFIG_XIP=y' in (build / '.config').read_text():
        raise ValueError('Refusing an XIP image')
    if not (console.parent == Path('/dev/serial/by-id') and re.fullmatch('[A-Fa-f0-9]{24}', probe)
            and f'_{probe}-' in console.name):
        raise ValueError('Select the same ST-Link by serial number and by-id console')

    commands = [
        'gdb_port disabled', 'tcl_port disabled', 'telnet_port disabled',
        f'adapter serial {probe}',
        # OpenOCD normally writes its verify helper over the SRAM vector table.
        '$_TARGETNAME configure -work-area-phys 0x20038000 -work-area-size 0x8000',
        'init', 'reset halt',
        f'load_image zephyr.bin {BASE:#x} bin', f'verify_image zephyr.bin {BASE:#x} bin',
        f'mww 0xe000ed08 {BASE:#x}', f'reg msp {sp:#x}', f'reg sp {sp:#x}',
        f'resume {start:#x}', 'sleep 3000', 'reset run', 'shutdown',
    ]
    with serial.Serial(str(console), 115200, timeout=0.2, exclusive=True) as port:
        port.reset_input_buffer()
        tool = ['openocd', '-f', 'board/st_nucleo_l4.cfg', '-c']
        try:
            subprocess.run([*tool, '; '.join(commands)], cwd=build, timeout=60, check=True)
        except (subprocess.SubprocessError, KeyboardInterrupt):
            subprocess.run([*tool, '; '.join([*commands[:4], 'init', 'reset run', 'shutdown'])],
                           timeout=20, check=True)
            raise
        end = time.monotonic() + 4
        data = bytearray()
        while time.monotonic() < end:
            data.extend(port.read(1024))
        print(data.decode(errors='replace'))
        if b'GPIO HIL PASS (0)' not in data:
            raise SystemExit('GPIO HIL failed or incomplete. Verify the installed image.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('console', type=Path)
    parser.add_argument('probe')
    args = parser.parse_args()
    if not os.environ.get('KFSW_HIL_LOCK_FD'):
        parser.error('Run through the fixture lock wrapper')
    fd = int(os.environ['KFSW_HIL_LOCK_FD'])
    cache = Path(os.environ.get('XDG_CACHE_HOME', Path.home() / '.cache'))
    lock = Path(os.environ.get('KFSW_HIL_LOCK_FILE', cache / 'kfsw/hil.lock'))
    if not os.path.samefile(fd, lock):
        parser.error('Invalid fixture lock')
    fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    run(args.build, args.console, args.probe)
