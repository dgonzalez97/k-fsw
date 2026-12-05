#!/usr/bin/env python3
"""Check B020 writer compilation and B019 boot policy in two sysbuild outputs."""
import pathlib
import subprocess
import sys

SYMBOLS = ('kfsw_fwu_session_golden', 'kfsw_golden_validate', 'kfsw_golden_copy')
def check(build, enabled):
    app = build / 'app/zephyr'
    config = (app / '.config').read_text()
    assert ('CONFIG_KFSW_GOLDEN_UPDATE=y' in config) == enabled, str(build)
    symbols = subprocess.check_output(['nm', str(app / 'zephyr.elf')], text=True)
    for symbol in SYMBOLS:
        assert any(line.endswith(' ' + symbol) for line in symbols.splitlines()) == enabled, symbol
    boot = (build / 'mcuboot/zephyr/.config').read_text()
    for symbol in ('MCUBOOT_DOWNGRADE_PREVENTION', 'MCUBOOT_HW_DOWNGRADE_PREVENTION'):
        assert f'CONFIG_{symbol}=y' not in boot, symbol
    assert 'CONFIG_KFSW_MCUBOOT_HOOK=y' in boot
    print(f'{build}: Golden writer {"present" if enabled else "absent"}; downgrade guards off')

if __name__ == '__main__':
    if len(sys.argv) not in (3, 4):
        raise SystemExit(__doc__ + '\nUsage: golden-update.py OFF_BUILD ON_BUILD [GOLDEN_BUILD]')
    check(pathlib.Path(sys.argv[1]), False)
    check(pathlib.Path(sys.argv[2]), True)

    if len(sys.argv) == 4:
        build = pathlib.Path(sys.argv[3])
        check(build, False)
        assert 'CONFIG_KFSW_GOLDEN_IMAGE=y' in (build / 'app/zephyr/.config').read_text()
        print('Golden composition cannot contain the Golden replacement writer')
