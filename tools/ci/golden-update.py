#!/usr/bin/env python3
"""Check B020 writer compilation and B019 boot policy in two sysbuild outputs."""
import pathlib
import subprocess
import sys

SYMBOLS = ('kfsw_fwu_session_golden', 'kfsw_golden_validate', 'kfsw_golden_copy')


def require(condition, message):
    # Not assert: python -O removes assertions, and this check with them.
    if not condition:
        raise SystemExit(f'GOLDEN UPDATE: FAIL {message}')


def check(build, enabled):
    app = build / 'app/zephyr'
    config = (app / '.config').read_text()
    state = 'present' if enabled else 'absent'
    require(('CONFIG_KFSW_GOLDEN_UPDATE=y' in config) == enabled,
            f'{build}: CONFIG_KFSW_GOLDEN_UPDATE must be {"y" if enabled else "n"}')
    symbols = subprocess.check_output(['nm', str(app / 'zephyr.elf')], text=True)
    for symbol in SYMBOLS:
        require(any(line.endswith(' ' + symbol) for line in symbols.splitlines()) == enabled,
                f'{build}: {symbol} must be {state}')
    boot = (build / 'mcuboot/zephyr/.config').read_text()
    for symbol in ('MCUBOOT_DOWNGRADE_PREVENTION', 'MCUBOOT_HW_DOWNGRADE_PREVENTION'):
        require(f'CONFIG_{symbol}=y' not in boot, f'{build}: MCUboot must not set CONFIG_{symbol}')
    require('CONFIG_KFSW_MCUBOOT_HOOK=y' in boot,
            f'{build}: MCUboot must set CONFIG_KFSW_MCUBOOT_HOOK')
    print(f'{build}: Golden writer {state}; downgrade guards off')

if __name__ == '__main__':
    if len(sys.argv) not in (3, 4):
        raise SystemExit(__doc__ + '\nUsage: golden-update.py OFF_BUILD ON_BUILD [GOLDEN_BUILD]')
    check(pathlib.Path(sys.argv[1]), False)
    check(pathlib.Path(sys.argv[2]), True)

    if len(sys.argv) == 4:
        build = pathlib.Path(sys.argv[3])
        check(build, False)
        require('CONFIG_KFSW_GOLDEN_IMAGE=y' in (build / 'app/zephyr/.config').read_text(),
                f'{build}: CONFIG_KFSW_GOLDEN_IMAGE must be y')
        print('Golden composition cannot contain the Golden replacement writer')
