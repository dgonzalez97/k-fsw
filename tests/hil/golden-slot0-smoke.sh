#!/usr/bin/env bash
# G6/G6b destructive bench procedure. Never part of software CI.
set -Eeuo pipefail
if [[ "${1:-}" != --execute ]]; then
    cat <<'HELP'
HIL: NOT RUN. Usage: golden-slot0-smoke.sh --execute primary|both <evidence-dir>
Requires KFSW_STLINK_SERIAL and KFSW_CONSOLE (/dev/serial/by-id identity).
Precondition: new MCUboot and in-place Golden provisioned; slot0 confirmed,
no pending swap, budget refilled. Capture both links and parameters separately.
primary: flip slot0 byte 0x08010400; expect Golden reason=2 next reset.
both: also corrupt Golden; expect ~30 s resets with identical budget dumps.
Restore the recorded signed artifacts after collecting evidence.
HELP
    exit 0
fi
mode="${2:?primary or both}"
[[ "$mode" == primary || "$mode" == both ]]
work="$(realpath -m "${3:?evidence directory}")"
: "${KFSW_STLINK_SERIAL:?bench ST-Link identity required}"
: "${KFSW_CONSOLE:?bench console by-id required}"
[[ "$KFSW_CONSOLE" == /dev/serial/by-id/* ]]
mkdir -p "$work"
root="$(cd "$(dirname "$0")/../../.." && pwd)"
cfg="$root/zephyr/boards/st/nucleo_l496zg/support/openocd.cfg"
python3 - "$work" "$mode" "$cfg" <<'PY'
import os
from pathlib import Path
import subprocess
import sys
import time
import serial

work, mode, cfg = sys.argv[1:]
work = Path(work)


def probe(*commands):
    args = ["openocd", "-f", cfg, "-c",
            "adapter serial " + os.environ["KFSW_STLINK_SERIAL"], "-c", "init"]
    for command in commands:
        args += ["-c", command]
    with (work / "openocd.log").open("a") as log:
        subprocess.run(args + ["-c", "shutdown"], stdout=log, stderr=log,
                       check=True, timeout=60)


probe("halt", f"dump_image {work}/slot0-before.bin 0x08010000 0x58000",
      f"dump_image {work}/golden-before.bin 0x080c0000 0x2f000")
regions = [("slot0", 0x08010000, 0x58000)]
if mode == "both":
    regions.append(("golden", 0x080c0000, 0x2f000))
for name, address, length in regions:
    data = bytearray((work / f"{name}-before.bin").read_bytes())
    data[0x400] ^= 1
    target = work / f"{name}-flipped.bin"
    target.write_bytes(data)
    probe("halt", f"flash erase_address {address:#x} {length:#x}",
          f"program {target} verify {address:#x}")

with serial.Serial(os.environ["KFSW_CONSOLE"], 115200, timeout=1) as console:
    probe("reset run")
    end = time.monotonic() + (80 if mode == "both" else 20)
    seen = bytearray()
    while time.monotonic() < end:
        seen.extend(console.read(console.in_waiting or 1))
    (work / "boot.log").write_bytes(seen)
if mode == "primary":
    assert b"image=golden" in seen and b"reason=2" in seen, seen.decode(errors="replace")
else:
    probe("halt", f"dump_image {work}/budget-before.bin 0x080ef000 0x1000", "resume")
    time.sleep(70)
    probe("halt", f"dump_image {work}/budget-after.bin 0x080ef000 0x1000", "resume")
    assert (work / "budget-before.bin").read_bytes() == (work / "budget-after.bin").read_bytes()
    assert seen.count(b"Golden unavailable") >= 2, "capture must show watchdog reset cycles"
probe("halt", f"dump_image {work}/slot0-after.bin 0x08010000 0x58000", "resume")
assert (work / "slot0-flipped.bin").read_bytes() == (work / "slot0-after.bin").read_bytes()
print("G6" + ("b" if mode == "both" else "") + ": byte comparison passed; record link evidence and parameters")
PY
