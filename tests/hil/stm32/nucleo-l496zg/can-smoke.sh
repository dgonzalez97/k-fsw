#!/usr/bin/env bash
# CSP over CAN between a NUCLEO-L496ZG and a host CAN adapter. The NUCLEO needs
# an external transceiver on PD0/PD1, and the bus needs termination.
#
#   sudo tests/hil/stm32/nucleo-l496zg/can-up.sh 500000 normal
#   tests/hil/stm32/nucleo-l496zg/can-smoke.sh
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../../../.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

# shellcheck source=tests/hil/resources/board.sh
source "$here/../../resources/board.sh"
hil_load_can_bench "$here/can-bench.env"
interface="${KFSW_CAN_INTERFACE:-can0}"
bitrate="${KFSW_CAN_BITRATE:-500000}"
flight="${KFSW_CAN_FLIGHT_NODE:-2}"
ground="${KFSW_CAN_GROUND_NODE:-17}"

fail() { echo "CAN SMOKE RESULT: FAIL - $*"; exit 1; }
skip() { echo "CAN SMOKE RESULT: NOT RUN - $*"; exit 0; }

read_bus_errors() {
	ip -details link show "$interface" |
		awk '/berr-counter/ {gsub(/[()]/, ""); print "tx" $6 "/rx" $8; exit}'
}

command -v ip >/dev/null || skip "ip is not available"
ip link show "$interface" >/dev/null 2>&1 || skip "no $interface; is the adapter plugged in?"

# CAN frames need another node to acknowledge them, so check the bus first.
state="$(ip -details link show "$interface" | awk '/can state/ {print $3; exit}')"
[[ "$state" == "ERROR-ACTIVE" ]] || skip "$interface is $state; bring it up with can-up.sh"

echo "CAN SMOKE: $interface at ${bitrate} bps, ground $ground to flight $flight"

cd "$root"
# shellcheck source=/dev/null
[[ -f .venv/bin/activate ]] && . .venv/bin/activate

profile_conf="$root/k-fsw/config/profiles/nucleo-can.conf"
profile_overlay="$root/k-fsw/config/profiles/nucleo-can.overlay"

if [[ "${1:-}" != "--no-build" ]]; then
	KFSW_EXTRA_CONF_FILE="$profile_conf" \
	KFSW_EXTRA_DTC_OVERLAY_FILE="$profile_overlay" \
	KFSW_BUILD_DIR="$root/build/hil/can/nucleo" \
		"$root/k-fsw/tools/build.sh" nucleo_l496zg >"$work/build.log" 2>&1 ||
		fail "the flight image did not build; see $work/build.log"
	flash_args=(--build-dir "$root/build/hil/can/nucleo" --runner openocd)
	# With two probes attached, openocd takes the first it finds, which is a
	# coin flip over which board gets this image.
	# The runner exports it; on its own, read it from the target profile.
	if [[ -z "${KFSW_STLINK_SERIAL:-}" ]]; then
		KFSW_STLINK_SERIAL="$(sed -n 's/^KFSW_STLINK_SERIAL=//p' \
			"$root/k-fsw/config/targets/nucleo_l496zg.env" 2>/dev/null || true)"
	fi
	[[ -n "${KFSW_STLINK_SERIAL:-}" ]] ||
		fail "no ST-Link serial, so this would flash whichever board answers first"
	flash_args+=(--cmd-pre-init "adapter serial $KFSW_STLINK_SERIAL")
	west flash "${flash_args[@]}" \
		>"$work/flash.log" 2>&1 || fail "could not flash the NUCLEO"
	"$root/k-fsw/tools/k-ground" build kfsw-gnd-can >"$work/ground.log" 2>&1 ||
		fail "the ground node did not build; see $work/ground.log"
	sleep 3
fi

ground_exe="$root/build/k-ground/kfsw-gnd-can-node-$ground/zephyr/zephyr.exe"
[[ -x "$ground_exe" ]] || fail "ground node $ground has not been built"

printf '%s\n' \
	"csp interfaces" \
	"csp ping $flight" \
	"csp ident $flight" \
	"param get $flight board_can_speed" \
	"param get $flight board_uid" \
	> "$work/commands"

errors_before="$(read_bus_errors)" || fail "could not read bus error counters before traffic"
[[ "$errors_before" =~ ^tx[0-9]+/rx[0-9]+$ ]] || fail "invalid bus error counters before traffic: $errors_before"

timeout 90 "$ground_exe" --uart_stdinout "--can-if=$interface" --stop_at=45.0 --no-color \
	-flash="$work/ground.bin" < "$work/commands" > "$work/session.log" 2>&1 || true
errors_after="$(read_bus_errors)" || fail "could not read bus error counters after traffic; berr_before=$errors_before"
echo "CAN SMOKE: berr_before=$errors_before berr_after=$errors_after"
sed -i 's/\x1b\[[0-9;]*[A-Za-z]//g' "$work/session.log"

grep -q "^CAN addr=" "$work/session.log" || fail "the ground node registered no CAN interface"
rtt="$(tr -d '\r' <"$work/session.log" |
	awk -v head="CSP ping $flight: success" '$0 == head { found = 1; next }
	     found && /^rtt_ms: / { print $2; exit }')"
[[ -n "$rtt" ]] || fail "no ping reply from node $flight over CAN"
grep -q "hostname: kfsw-$flight" "$work/session.log" ||
	fail "node $flight did not identify itself"
speed="$(sed -n "s/^$flight:board_can_speed = \([0-9]*\).*/\1/p" "$work/session.log" | head -1)"
[[ "$speed" == "$bitrate" ]] || fail "node $flight reports board_can_speed=$speed, expected $bitrate"
grep -q "^$flight:board_uid = " "$work/session.log" || fail "no string parameter read over CAN"

# Frames counted by the adapter, to show the bus carried traffic.
read -r rx tx < <(ip -s link show "$interface" |
	awk '/RX:/{getline; r=$2} /TX:/{getline; t=$2} END{print r, t}')
[[ "$errors_after" =~ ^tx[0-9]+/rx[0-9]+$ ]] || fail "invalid bus error counters after traffic: $errors_after"
[[ "$errors_before" == "$errors_after" ]] ||
	fail "bus error counters changed: berr_before=$errors_before berr_after=$errors_after"

echo "CAN SMOKE RESULT: PASS interface=$interface bitrate=$bitrate rtt_ms=$rtt" \
	"ident=yes params=yes packets=rx:$rx/tx:$tx berr_before=$errors_before berr_after=$errors_after berr_unchanged=yes"
