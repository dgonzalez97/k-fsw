#!/usr/bin/env bash
set -Eeuo pipefail
source "$(dirname "$0")/../tools/_common.sh" linux
build_root="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/tests/boot-budget"
fixture="$KFSW_REPO_DIR/tests/unit/services_boot_budget"
work_dir="$(mktemp -d /tmp/kfsw-boot-budget.XXXXXX)"
trap 'rm -rf -- "$work_dir"' EXIT
west build -b native_sim/native/64 -d "$build_root" "$fixture" -- \
    -DUSER_CACHE_DIR="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/cache"
python3 - "$build_root/zephyr/zephyr.exe" "$work_dir" <<'PYTEST'
from pathlib import Path
import subprocess
import sys

executable, directory = sys.argv[1:]
flash = Path(directory) / "flash.bin"


def run(case, marker, *extra):
    result = subprocess.run(
        [executable, "--no-color", f"-flash={flash}", "-boot_budget_hosted",
         f"-test=boot_budget::test_hosted_{case}", *extra],
        text=True, capture_output=True, timeout=30, check=False)
    if result.returncode or marker not in result.stdout.splitlines():
        raise SystemExit(f"{case}: exit {result.returncode}, expected {marker!r}\n"
                         f"{result.stdout}\n{result.stderr}")
    print(marker)


run("prepare", "MODEL: prepared")
initial = flash.read_bytes()
if len(initial) != 0x200000:
    raise SystemExit(f"expected 2 MiB native flash, got {len(initial)} bytes")
for left in (2, 1, 0):
    run("boot", f"MODEL: image=0 left={left} reason=0 entries=0")
for _ in range(3):
    run("boot", "MODEL: image=1 left=0 reason=1 entries=1")
run("refill", "MODEL: refilled")
run("boot", "MODEL: image=0 left=2 reason=0 entries=1")
data = flash.read_bytes()
if data[:0x181000] != initial[:0x181000]:
    raise SystemExit("image partitions changed")
if data[0x183000:] != initial[0x183000:]:
    raise SystemExit("flash outside store changed")
# Actual byte cuts before NVS commits the new evidence (16 data + 8 ATE bytes).
run("prepare", "MODEL: prepared")
baseline = flash.read_bytes()
for cut in range(1, 25):
    flash.write_bytes(baseline)
    run("entry_cut", f"ENTRY CUT: {cut}", f"-entry_cut={cut}")
    # Previous primary evidence survives every interrupted append.
    run("boot", "MODEL: image=0 left=2 reason=0 entries=0")
print("BOOT BUDGET RESULT: PASS (persistent hosted decision model; no MCUboot execution)")
PYTEST

if [[ -n "${KFSW_BOOT_BUDGET_RECEIPT:-}" ]]; then
	mkdir -p "$(dirname "$KFSW_BOOT_BUDGET_RECEIPT")"
	(set -C; git -C "$KFSW_REPO_DIR" rev-parse HEAD >"$KFSW_BOOT_BUDGET_RECEIPT")
fi
