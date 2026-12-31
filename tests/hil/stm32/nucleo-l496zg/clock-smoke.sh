#!/usr/bin/env bash
# Checks that the board's RTC keeps counting across a commanded reset, so
# everything gated on a valid clock keeps working without a ground pass.
#
# Hardware: NUCLEO-L496ZG on ST-LINK. No radio.
set -Eeuo pipefail

CLOCK_TOOL="$(readlink -f "${BASH_SOURCE[0]}")"
CLOCK_DIR="$(dirname "$CLOCK_TOOL")"
KFSW_REPO_DIR="$(dirname "$(dirname "$(dirname "$(dirname "$CLOCK_DIR")")")")"

source "$KFSW_REPO_DIR/tools/_common.sh" nucleo_l496zg

debug_serial="${KFSW_DEBUG_SERIAL:-$KFSW_SERIAL}"
work_dir="$(mktemp -d /tmp/kfsw-clock-smoke.XXXXXX)"
capture_pid=""
serial_stty=""
failures=0
build_image=yes

cleanup()
{
	# Leave no snapshot: the next image would boot with this one's routes.
	[[ -n "$serial_stty" ]] && printf 'param clear\r\n' >"$debug_serial" && sleep 1 || true
	[[ -n "$capture_pid" ]] && kill "$capture_pid" 2>/dev/null || true
	wait 2>/dev/null || true
	[[ -n "$serial_stty" ]] && stty -F "$debug_serial" "$serial_stty" 2>/dev/null || true
	rm -rf -- "$work_dir"
}
trap cleanup EXIT

while [[ $# -gt 0 ]]; do
	case "$1" in
	--serial)
		debug_serial="${2:?--serial requires a device path}"
		shift 2
		;;
	--no-build)
		build_image=no
		shift
		;;
	-h|--help)
		echo "Usage: clock-smoke.sh [--serial PATH] [--no-build]"
		exit 0
		;;
	*)
		echo "ERROR: unknown argument: $1" >&2
		exit 2
		;;
	esac
done

fail()
{
	printf '  [FAIL] %s\n' "$1" >&2
	failures=$((failures + 1))
}

# Where wait_for starts reading. Moved forward before a reset, because the first
# boot already printed @READY.
console_start=0

wait_for()
{
	local needle="$1" deadline=$((SECONDS + ${2:-30}))

	while ((SECONDS < deadline)); do
		tail -c "+$((console_start + 1))" "$work_dir/node.log" | grep -a -- "$needle" >/dev/null &&
			return 0
		sleep 0.5
	done
	return 1
}

[[ -e "$debug_serial" ]] || { echo "ERROR: no board at $debug_serial" >&2; exit 2; }

if [[ "$build_image" == yes ]]; then
	KFSW_PRISTINE=always "$KFSW_REPO_DIR/tools/build.sh" nucleo_l496zg \
		>"$work_dir/build.log" 2>&1 || { cat "$work_dir/build.log" >&2; exit 1; }
fi

grep -q '^CONFIG_RTC=y$' "$KFSW_BUILD_DIR/zephyr/.config" ||
	{ echo "ERROR: this image has no RTC; the clock cannot outlive a reset" >&2; exit 2; }

serial_stty="$(stty -F "$debug_serial" -g)"
stty -F "$debug_serial" "$KFSW_SERIAL_BAUD" cs8 -cstopb -parenb -crtscts raw -echo
timeout 240s cat "$debug_serial" >"$work_dir/node.log" &
capture_pid=$!

kfsw_west_flash -d "$KFSW_BUILD_DIR" --runner openocd >"$work_dir/flash.log" 2>&1 ||
	{ cat "$work_dir/flash.log" >&2; exit 1; }
wait_for "@READY " 60 || { echo "ERROR: the board never reported readiness" >&2; exit 1; }

# Two boards answer on this bench, and not with the same composition.
answered="$(sed -n 's/.*@BOOT .*board=\([^ ]*\).*/\1/p' "$work_dir/node.log" | head -1)"
if [[ "$answered" != "$ZEPHYR_BOARD"* ]]; then
	echo "ERROR: ${answered:-nothing} answered on $debug_serial, expected $ZEPHYR_BOARD" >&2
	exit 1
fi

echo "CLOCK SMOKE"

printf '%s\r\n' 'param set echo_enabled 1' >"$debug_serial"
sleep 1

# A time well above the floor, so it can't be mistaken for an unset clock.
set_seconds=1788400000
printf '%s\r\n' "csp clock set $set_seconds" >"$debug_serial"
wait_for "clock: " 20 || fail "the clock could not be set"
sleep 2

# The local command: the node refuses a reboot it sends to itself over CSP.
console_start="$(stat -c %s "$work_dir/node.log")"
printf '%s\r\n' "reboot ${KFSW_REBOOT_PIN:-1234}" >"$debug_serial"
wait_for "reset_cause=software" 60 || fail "the board did not reset on command"
wait_for "@READY " 60 || fail "the board did not come back"
sleep 2

# The clock must still be running: later than the value that was set.
printf '%s\r\n' 'csp clock' >"$debug_serial"
sleep 3
after="$(tr -d '\r' <"$work_dir/node.log" | sed 's/\x1b\[[0-9;]*m//g' |
	sed -n 's/^clock: .*(\([0-9]\{10\}\)\..*/\1/p' | tail -1)"

if [[ -z "$after" ]]; then
	fail "the clock reported nothing after the reset"
elif [[ "$after" -lt "$set_seconds" ]]; then
	fail "the clock went backwards across the reset ($after < $set_seconds)"
elif [[ "$after" -eq "$set_seconds" ]]; then
	fail "the clock was restored but is not running ($after)"
else
	printf '  [ok]   the clock kept running across the reset (+%ss)\n' \
		"$((after - set_seconds))"
fi


if [[ "$failures" -eq 0 ]]; then
	echo "CLOCK SMOKE RESULT: PASS after=$after set=$set_seconds"
else
	echo "CLOCK SMOKE RESULT: FAIL ($failures)"
	exit 1
fi
