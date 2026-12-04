#!/usr/bin/env bash
set -Eeuo pipefail
source "$(dirname "$0")/../tools/_common.sh" linux

build_root="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/tests/boot-budget"
fixture="$KFSW_REPO_DIR/tests/unit/services_boot_budget"
work_dir="$(mktemp -d /tmp/kfsw-boot-budget.XXXXXX)"
trap 'rm -rf -- "$work_dir"' EXIT

west build -b native_sim/native/64 -d "$build_root/app" "$fixture" -- \
    -DUSER_CACHE_DIR="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/cache"
west build -b native_sim/native/64 -d "$build_root/golden" "$fixture" -- \
    -DEXTRA_CONF_FILE="$fixture/golden.conf" \
    -DUSER_CACHE_DIR="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/cache"

python3 - "$build_root" "$work_dir" <<'PYTEST'
from pathlib import Path
import subprocess
import shutil
import sys

build, work = map(Path, sys.argv[1:])
flash = work / "flash.bin"

def run(image, case, marker, *extra):
    result = subprocess.run(
        [str(build / image / "zephyr/zephyr.exe"), "--no-color",
         f"-flash={flash}", "-boot_budget_hosted", f"-test=boot_budget::{case}", *extra],
        text=True, capture_output=True, timeout=30, check=False)
    (work / f"{image}-{case}.log").write_text(result.stdout + result.stderr)
    assert result.returncode == 0, result.stdout + result.stderr
    assert marker in result.stdout, result.stdout + result.stderr
    print(marker)

run("app", "test_hosted_prepare", "BOOT BUDGET: prepared left=3")
run("app", "test_hosted_inspect", "BOOT BUDGET: application left=2")
run("app", "test_hosted_inspect", "BOOT BUDGET: application left=1")
# Three attempts means three startups: the one that spends the last attempt
# still runs the application, and the startup after it finds nothing left.
run("app", "test_hosted_inspect", "BOOT BUDGET: application left=0")
claim_base = work / "claim-base.bin"
shutil.copyfile(flash, claim_base)
run("app", "test_hosted_inspect", "BOOT BUDGET: reset into installed Golden")
# The hosted bootloader model selects the recovery executable only after the
# actual installer has placed all recovery bytes in the secondary flash slot.
data = flash.read_bytes()
assert data[0x180000:0x181000] == data[0x76000:0x77000], "Golden copy differs"
run("golden", "test_hosted_golden",
    "BOOT BUDGET: Golden up; no budget consumed; self-install refused")
run("golden", "test_hosted_golden",
    "BOOT BUDGET: Golden up; no budget consumed; self-install refused")
# The install that brings recovery in refills the budget, but that write may
# fail without failing the install. Leave the record empty and restart: the
# next recovery startup has to put the count back on its own.
run("golden", "test_hosted_drain", "BOOT BUDGET: drained left=0")
run("golden", "test_hosted_golden_refills_at_startup",
    "BOOT BUDGET: Golden refilled at startup left=3")
# Golden startup refill deliberately leaves pending across fresh processes.
run("app", "test_hosted_blocked", "BOOT BUDGET: persistent guard blocks recovery")
run("app", "test_hosted_blocked", "BOOT BUDGET: persistent guard blocks recovery")
pending_base = work / "pending-base.bin"
shutil.copyfile(flash, pending_base)
run("app", "test_hosted_compact", "GUARD: compaction writes=")
run("app", "test_hosted_blocked", "BOOT BUDGET: persistent guard blocks recovery")

# Stop at each byte of a guard append, including its allocation entry.
# Before commit eligibility may survive; no installation erase has been admitted.
for cut in range(1, 17):
    shutil.copyfile(claim_base, flash)
    # Avoid automatic recovery before the selected test installs its callback.
    run("golden", "test_hosted_golden_refills_at_startup",
        "BOOT BUDGET: Golden refilled at startup left=3")
    before = flash.read_bytes()
    run("app", "test_hosted_claim", f"GUARD CUT: byte {cut}", f"-guard_cut={cut}")
    assert flash.read_bytes()[0x76000:0xfc000] == before[0x76000:0xfc000]
    run("app", "test_hosted_guard_check", "GUARD: recovered state=")

shutil.copyfile(claim_base, flash)
run("golden", "test_hosted_golden_refills_at_startup",
    "BOOT BUDGET: Golden refilled at startup left=3")
run("app", "test_hosted_claim", "GUARD CUT: committed claim", "-guard_claim_committed")
run("app", "test_hosted_blocked", "BOOT BUDGET: persistent guard blocks recovery")

# Interrupt compaction while history is already pending. Reopening must keep it.
for cut in (1, 8, 16, 4000, 4072, 4080, 4096, 4104, 4200, 8000):
    shutil.copyfile(pending_base, flash)
    run("app", "test_hosted_compact", f"GUARD CUT: byte {cut}", f"-guard_cut={cut}")
    run("app", "test_hosted_blocked", "BOOT BUDGET: persistent guard blocks recovery")
shutil.copyfile(pending_base, flash)
run("app", "test_hosted_compact", "GUARD CUT: partial sector erase", "-guard_erase_cut")
run("app", "test_hosted_blocked", "BOOT BUDGET: persistent guard blocks recovery")

# Both closed-sector mount refusal persists unchanged across repeated processes.
shutil.copyfile(pending_base, flash)
data = bytearray(flash.read_bytes())
for start in (0x181000, 0x182000):
    data[start + 4096 - 8:start + 4096] = bytes(8)
flash.write_bytes(data)
for _ in range(2):
    before = flash.read_bytes()[0x181000:0x183000]
    run("app", "test_hosted_unavailable", "GUARD: damaged store refused")
    assert flash.read_bytes()[0x181000:0x183000] == before, "damaged history changed"
print("BOOT BUDGET RESULT: PASS (hosted bootloader model)")
PYTEST
