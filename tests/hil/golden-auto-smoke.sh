#!/usr/bin/env bash
# MCUboot selects Golden in place on the startup after the last attempt.
set -Eeuo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
# Recovery evidence is the deliverable, so the captures are kept either way.
# A directory given as the first argument is where they land.
work="${1:-$(mktemp -d /tmp/kfsw-golden-auto.XXXXXX)}"
mkdir -p "$work"
trap 'echo "GOLDEN AUTO: evidence in $work"' EXIT

fail() { echo "GOLDEN AUTO RESULT: FAIL - $*"; exit 1; }
skip() { echo "GOLDEN AUTO RESULT: NOT RUN - $*"; exit 0; }

bench="$here/stm32/nucleo-l496zg/can-bench.env"
[[ -f "$bench" ]] || skip "missing L496 bench configuration"
set -a
# shellcheck source=/dev/null
. "$bench"
set +a

probe="${KFSW_STLINK_SERIAL:-${KFSW_L496_STLINK:-}}"
[[ -n "$probe" ]] || skip "set KFSW_STLINK_SERIAL from the bench environment"
mapfile -t consoles < <(find /dev/serial/by-id -maxdepth 1 -name "*$probe*-if02" -print 2>/dev/null)
(( ${#consoles[@]} )) || skip "no L496 console; is it plugged in?"
(( ${#consoles[@]} == 1 )) || fail "multiple consoles matched the probe serial"
console="${consoles[0]}"
key="${KFSW_MCUBOOT_KEY:-$HOME/.config/kfsw/mcuboot-signing-key.pem}"
[[ -f "$key" ]] || skip "no MCUboot signing key"

cd "$root"
# shellcheck source=/dev/null
[[ -f "$root/../.venv/bin/activate" ]] && . "$root/../.venv/bin/activate"
python3 -c "import serial" 2>/dev/null || skip "no pyserial; install it in the workspace .venv"
openocd_cfg="$root/../zephyr/boards/st/nucleo_l496zg/support/openocd.cfg"

# One exchange on the console: write the commands, return what came back.
board() {
	python3 - "$console" "$1" "${2:-4}" <<'PYTHON'
import sys, time, serial

# Reopening the port right after a capture drops the first writes on a USB
# serial device, so wake the shell and wait for its prompt before commanding.
with serial.Serial(sys.argv[1], 115200, timeout=1) as link:
    time.sleep(0.5)
    seen = ""
    deadline = time.time() + 20.0
    while time.time() < deadline:
        link.write(b"\n")
        time.sleep(0.5)
        seen += link.read(link.in_waiting or 1).decode(errors="replace")
        if "kfsw" in seen and "$" in seen:
            break
    else:
        raise SystemExit("no shell prompt")
    link.reset_input_buffer()
    for command in sys.argv[2].split(";"):
        link.write(f"{command}\n".encode())
        time.sleep(0.8)
    time.sleep(float(sys.argv[3]))
    sys.stdout.write(link.read(link.in_waiting or 1).decode(errors="replace"))
PYTHON
}

capture_boot() {
	python3 - "$console" "$1" <<'PYTHON'
import sys, time, serial
deadline = time.time() + float(sys.argv[2])
with serial.Serial(sys.argv[1], 115200, timeout=1) as link:
    seen = ""
    while time.time() < deadline:
        seen += link.read(link.in_waiting or 1).decode(errors="replace")
        if "@READY" in seen:
            break
        time.sleep(0.2)
sys.stdout.write(seen)
PYTHON
}

# The board must be carrying this tree's image, or image=golden cannot appear
# whatever the budget does. golden.sh writes the recovery partition as well.
profiles="$root/config/profiles"
KFSW_SYSBUILD=1 KFSW_PRISTINE=always KFSW_MCUBOOT_KEY="$key" \
	KFSW_BUILD_DIR="$root/../build/hil/golden-auto/flight" \
	KFSW_EXTRA_CONF_FILE="$profiles/nucleo-mcuboot.conf;$profiles/nucleo-mcuboot-fwu.conf;$profiles/nucleo-can.conf" \
	KFSW_EXTRA_DTC_OVERLAY_FILE="$profiles/nucleo-mcuboot-flash.overlay;$profiles/nucleo-mcuboot.overlay;$profiles/nucleo-mcuboot-fwu.overlay;$profiles/nucleo-can.overlay" \
	KFSW_MCUBOOT_DTC_OVERLAY_FILE="$profiles/nucleo-mcuboot-flash.overlay" \
	"$root/tools/build.sh" nucleo_l496zg >"$work/build.log" 2>&1 ||
	fail "the flight image did not build; see $work/build.log"
"$root/tools/golden.sh" build >"$work/golden-build.log" 2>&1 ||
	fail "the recovery image did not build; see $work/golden-build.log"
"$root/tools/golden.sh" flash >"$work/golden-flash.log" 2>&1 ||
	fail "the recovery image was not written; see $work/golden-flash.log"
west flash -d "$root/../build/hil/golden-auto/flight" --runner openocd \
	--cmd-pre-init "adapter serial $probe" >"$work/flash.log" 2>&1 ||
	fail "could not flash the flight image; see $work/flash.log"

# Let the board finish booting before talking to it, or the console still
# carries the recovery upload's output and the reply is never seen.
capture_boot 60 >"$work/first-boot.log" 2>&1 || true
grep -q "@READY" "$work/first-boot.log" ||
	fail "the board did not report readiness after the flash; see $work/first-boot.log"

board "mcuboot confirm;mcuboot" >"$work/confirm.log" 2>&1 || true
grep -q "confirmed: 1" "$work/confirm.log" ||
	fail "the running image is not confirmed, so a revert would mask the budget; see $work/confirm.log"

board "golden status" >"$work/golden.log" 2>&1 || true
grep -qE "recovery image: present([^[:alnum:]]|$)" "$work/golden.log" ||
	fail "no recovery image reported in the golden partition; see $work/golden.log"

board "golden attempts 1" >"$work/attempts.log" 2>&1 || true
grep -q "attempts left: 1 of" "$work/attempts.log" ||
	fail "the budget was not set to one attempt; see $work/attempts.log"
echo "GOLDEN AUTO: one attempt left, image confirmed, recovery image present"

# Every primary start spends one attempt, including a commanded reset.
reset_board() {
	timeout 60 openocd -f "$openocd_cfg" -c "adapter serial $probe" \
		-c "init; reset run; exit" >"$work/reset-$1.log" 2>&1 ||
		fail "could not reset the board; see $work/reset-$1.log"
}

# Require one complete startup. A second boot could otherwise mix a stale
# budget report with an unrelated image or readiness marker.
check_startup() {
	awk -v image="$2" -v reason="$3" '
		/@BOOT[[:space:]]/ {
			boots++
			valid = ($0 ~ ("[[:space:]]image=" image "([[:space:]]|$)"))
		}
		/Boot budget: / {
			reports++
			budget = valid && /Boot budget: left=0[[:space:]]/ &&
				($0 ~ ("[[:space:]]reason=" reason "([[:space:]]|$)"))
		}
		/@READY([[:space:]]|$)/ { ready = budget }
		END { exit !(boots == 1 && reports == 1 && ready) }
	' "$1"
}

reset_board one
capture_boot 60 >"$work/spend.log" 2>&1 || fail "capture failed; see $work/spend.log"
check_startup "$work/spend.log" application 0 ||
	fail "expected ready flight with zero attempts left; see $work/spend.log"
echo "GOLDEN AUTO: the last attempt is spent and the application still ran"

reset_board two
capture_boot 120 >"$work/boot.log" 2>&1 || fail "capture failed; see $work/boot.log"
check_startup "$work/boot.log" golden 1 ||
	fail "expected ready Golden with budget reason 1; see $work/boot.log"
echo "GOLDEN AUTO RESULT: PASS - exhausted budget selected Golden in place"
echo "GOLDEN AUTO: the board is now running Golden; restore the application with west flash"
