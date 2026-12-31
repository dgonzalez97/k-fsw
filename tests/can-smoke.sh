#!/usr/bin/env bash
# Hosted CSP over CAN; --routes adds an independent node-16 KISS link and
# checks direct routes and forwarding between the two links.
#
# Needs vcan0. Create it once with: sudo k-fsw/tests/vcan-up.sh
set -Eeuo pipefail

KFSW_CAN_TEST="$(readlink -f "${BASH_SOURCE[0]}")"
KFSW_TESTS_DIR="$(dirname "$KFSW_CAN_TEST")"
KFSW_REPO_DIR="$(dirname "$KFSW_TESTS_DIR")"
KFSW_WORKSPACE_ROOT="$(dirname "$KFSW_REPO_DIR")"

interface="${KFSW_CAN_INTERFACE:-vcan0}"
root="$(realpath -m -- "${KFSW_OUTPUT_ROOT:-$KFSW_WORKSPACE_ROOT/build}")"
export KFSW_OUTPUT_ROOT="$root"
mode=smoke
case "${1:-}" in
	--terminal) mode=terminal; shift ;;
	--routes) mode=routes; shift ;;
esac
phase=both
case "${1:-}" in
	--build-only) phase=build; shift ;;
	--run-only) phase=run; shift ;;
esac
if [[ $# -ne 0 || ( "$mode" == terminal && "$phase" != both ) ]]; then
	echo "Usage: $0 [--routes] [--build-only|--run-only] or $0 --terminal"
	exit 2
fi

node2_build_dir="$root/tests/linux-can"
node17_build_dir="$root/k-ground/kfsw-gnd-can-node-17"
node16_build_dir="$root/tests/linux-kiss-16"
node2_conf="$KFSW_TESTS_DIR/config/linux-can.conf"
if [[ "$mode" == routes ]]; then
	node2_build_dir="$root/tests/linux-can-routes"
	node17_build_dir="$root/tests/linux-can-routes-17"
	node2_conf="$KFSW_TESTS_DIR/config/linux-can-routes.conf"
fi
node2_executable="$node2_build_dir/zephyr/zephyr.exe"
node17_executable="$node17_build_dir/zephyr/zephyr.exe"
node16_executable="$node16_build_dir/zephyr/zephyr.exe"

# Robot gives the cold builds a separate budget. Keep direct calls self-contained.
build_nodes()
{
	if [[ "$mode" != terminal || ! -x "$node2_executable" ]]; then
		KFSW_BUILD_DIR="$node2_build_dir" \
			KFSW_EXTRA_CONF_FILE="$node2_conf" \
			KFSW_EXTRA_DTC_OVERLAY_FILE="$KFSW_TESTS_DIR/config/linux-can.overlay" \
			"$KFSW_REPO_DIR/tools/build.sh" linux
	fi
	if [[ "$mode" == routes ]]; then
		KFSW_BUILD_DIR="$node17_build_dir" \
			KFSW_EXTRA_CONF_FILE="$KFSW_TESTS_DIR/config/linux-can.conf;$KFSW_REPO_DIR/config/profiles/ground-can.conf" \
			KFSW_EXTRA_DTC_OVERLAY_FILE="$KFSW_TESTS_DIR/config/linux-can.overlay" \
			"$KFSW_REPO_DIR/tools/build.sh" linux
		KFSW_BUILD_DIR="$node16_build_dir" \
			KFSW_EXTRA_CONF_FILE="$KFSW_REPO_DIR/config/profiles/ground-kiss.conf" \
			"$KFSW_REPO_DIR/tools/build.sh" linux
	elif [[ "$mode" != terminal || ! -x "$node17_executable" ]]; then
		KGROUND_BUILD_ROOT="$root/k-ground" KGROUND_STATION_DIR="$KFSW_REPO_DIR/ground-station" \
			"$KFSW_REPO_DIR/tools/k-ground" build kfsw-gnd-can
	fi
}

check_images()
{
	local images=("$node2_executable" "$node17_executable")
	local image
	if [[ "$mode" == routes ]]; then images+=("$node16_executable"); fi
	for image in "${images[@]}"; do
		if [[ ! -x "$image" || ! -f "$image" ]]; then
			echo "ERROR: missing hosted CAN executable: $image"
			exit 1
		fi
	done
}

case "$phase" in
	build) build_nodes; check_images; exit 0 ;;
	run) check_images ;;
esac

work_dir="$(mktemp -d /tmp/kfsw-can-smoke.XXXXXX)"
node2_pid=""
node17_pid=""
node16_pid=""
bridge_pid=""
relay_pid=""

cleanup()
{
	[[ -n "$bridge_pid" ]] && kill "$bridge_pid" 2>/dev/null || true
	[[ -n "$node16_pid" ]] && kill "$node16_pid" 2>/dev/null || true
	[[ -n "$relay_pid" ]] && kill "$relay_pid" 2>/dev/null || true
	[[ -n "$node2_pid" ]] && kill "$node2_pid" 2>/dev/null || true
	[[ -n "$node17_pid" ]] && kill "$node17_pid" 2>/dev/null || true
	wait 2>/dev/null || true
	exec 3>&- 4>&- 5>&-
	rm -rf -- "$work_dir"
}

fail()
{
	echo "CAN RESULT: FAIL"
	echo "  $1"

	for log_file in node2.log node17.log node16.log socat.log; do
		if [[ -s "$work_dir/$log_file" ]]; then
			echo "--- $log_file ---"
			sed -n '1,200p' "$work_dir/$log_file"
		fi
	done

	exit 1
}

wait_for_output()
{
	local file="$1"
	local expected="$2"
	local process_pid="$3"

	for _ in {1..300}; do
		grep -Fq "$expected" "$file" 2>/dev/null && return 0
		kill -0 "$process_pid" 2>/dev/null || return 1
		sleep 0.05
	done

	return 1
}

trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

ip link show "$interface" >"$work_dir/interface.log" 2>&1 || \
	fail "$interface is unavailable: $(cat "$work_dir/interface.log")"

if [[ "$mode" == routes ]]; then
	command -v socat >/dev/null 2>&1 || fail "socat is required"
fi
if [[ "$phase" == both ]]; then
	build_nodes
	check_images
fi

mkfifo "$work_dir/node2.in" "$work_dir/node17.in" "$work_dir/node16.in"
exec 3<>"$work_dir/node2.in"
exec 4<>"$work_dir/node17.in"
exec 5<>"$work_dir/node16.in"

"$node2_executable" --uart_stdinout --device_id=2 --no-color \
	--can-if="$interface" -flash="$work_dir/node2-flash.bin" \
	<&3 >"$work_dir/node2.log" 2>&1 &
node2_pid=$!

"$node17_executable" --uart_stdinout --device_id=17 --no-color \
	--can-if="$interface" -flash="$work_dir/node17-flash.bin" \
	<&4 >"$work_dir/node17.log" 2>&1 &
node17_pid=$!

wait_for_output "$work_dir/node2.log" "@READY " "$node2_pid" || \
	fail "node 2 did not report readiness"
wait_for_output "$work_dir/node17.log" "@READY " "$node17_pid" || \
	fail "node 17 did not report readiness"

if [[ "$mode" == "routes" ]]; then
	"$node16_executable" --uart_stdinout --device_id=16 --no-color \
		-flash="$work_dir/node16-flash.bin" <&5 >"$work_dir/node16.log" 2>&1 &
	node16_pid=$!
	for node in 2 17 16; do
		case "$node" in
			2) node_pid="$node2_pid" ;;
			17) node_pid="$node17_pid" ;;
			16) node_pid="$node16_pid" ;;
		esac
		wait_for_output "$work_dir/node$node.log" "@READY " "$node_pid" ||
			fail "node $node did not report readiness"
		wait_for_output "$work_dir/node$node.log" "@SERVICES " "$node_pid" ||
			fail "node $node did not start its services"
	done
	for node in 2 16; do
		node_pid="$node2_pid"
		[[ "$node" != 16 ]] || node_pid="$node16_pid"
		wait_for_output "$work_dir/node$node.log" "uart_1 connected to pseudotty: " "$node_pid" ||
			fail "node $node did not expose its CSP UART"
	done
	node2_pty="$(sed -n 's/^uart_1 connected to pseudotty: //p' "$work_dir/node2.log" | head -1)"
	node16_pty="$(sed -n 's/^uart_1 connected to pseudotty: //p' "$work_dir/node16.log" | head -1)"
	socat -d -d "$node2_pty,raw,echo=0" "$node16_pty,raw,echo=0" \
		>"$work_dir/socat.log" 2>&1 &
	bridge_pid=$!
	wait_for_output "$work_dir/socat.log" "starting data transfer loop" "$bridge_pid" ||
		fail "the KISS bridge did not become ready"

	printf '%s\n' 'csp routes' 'csp ping 17' 'csp ping 16' 'csp ident 16' >&3
	wait_for_output "$work_dir/node2.log" "CSP ping 17: success" "$node2_pid" ||
		fail "node 2 could not ping node 17 over CAN"
	wait_for_output "$work_dir/node2.log" "CSP ping 16: success" "$node2_pid" ||
		fail "node 2 could not ping node 16 over KISS"
	wait_for_output "$work_dir/node2.log" "hostname: ground-kiss" "$node2_pid" ||
		fail "node 16 identity did not arrive over KISS"
	grep -Fq '17/14 -> CAN direct' "$work_dir/node2.log" || fail "node 17 route is not CAN"
	grep -Fq '16/14 -> KISS direct' "$work_dir/node2.log" || fail "node 16 route is not KISS"

	# The endpoints have one link each, so these exchanges require forwarding.
	printf '%s\n' 'csp ping 16' >&4
	wait_for_output "$work_dir/node17.log" "CSP ping 16: success" "$node17_pid" ||
		fail "CAN to KISS forwarding failed"
	printf '%s\n' 'csp ping 17' >&5
	wait_for_output "$work_dir/node16.log" "CSP ping 17: success" "$node16_pid" ||
		fail "KISS to CAN forwarding failed"
	printf '%s\n' 'csp interfaces' 'csp counters' >&3
	printf '%s\n' 'csp interfaces' 'csp counters' >&4
	printf '%s\n' 'csp interfaces' 'csp counters' >&5
	for node in 2 17 16; do
		case "$node" in
			2) node_pid="$node2_pid" ;;
			17) node_pid="$node17_pid" ;;
			16) node_pid="$node16_pid" ;;
		esac
		wait_for_output "$work_dir/node$node.log" "last_can_error=0 (none)" "$node_pid" ||
			fail "node $node did not report clean CAN counters"
		grep -Fq 'buffer_out=0 conn_out=0 conn_ovf=0 conn_noroute=0 invalid_reply=0' \
			"$work_dir/node$node.log" || fail "node $node reported a CSP error"
		cat "$work_dir/node$node.log"
	done
	for link in CAN KISS; do
		grep -Eq "^$link addr=2/0 default=(yes|no) tx=[1-9][0-9]* rx=[1-9][0-9]*" \
			"$work_dir/node2.log" || fail "node 2 did not carry traffic both ways on $link"
	done
	echo "CAN ROUTES RESULT: PASS"
	exit 0
fi

if [[ "$mode" == "terminal" ]]; then
	tail -n 0 -F "$work_dir/node17.log" &
	relay_pid=$!
	echo "KFSW CAN TERMINAL: READY (interactive node 17; node 2 is on $interface)"
	while IFS= read -r shell_command; do
		printf '%s\n' "$shell_command" >&4
	done
	exit 0
fi

printf '%s\n' 'csp ping 17' >&3
printf '%s\n' \
	'csp ping 2' \
	'csp ident 2' \
	'param get 2 board_uid' \
	'param get 2 board_node_id' \
	'comms can info' \
	'comms can test 2' \
	'comms can test 17' >&4

# Sample both nodes after the last exchange. A successful first ping
# does not rule out an error during the following parameter requests.
wait_for_output "$work_dir/node2.log" "CSP ping 17: success" "$node2_pid" ||
	fail "node 2 could not ping node 17 over $interface"
wait_for_output "$work_dir/node17.log" "node 17 is not reached through CAN" "$node17_pid" ||
	fail "comms can test did not report refusal of this node's own address"
printf '%s\n' 'csp interfaces' 'csp counters' >&3
printf '%s\n' 'csp interfaces' 'csp counters' >&4
wait_for_output "$work_dir/node2.log" "last_can_error=" "$node2_pid" || \
	fail "node 2 did not finish its counters"
wait_for_output "$work_dir/node17.log" "last_can_error=" "$node17_pid" || \
	fail "node 17 did not finish its counters"
grep -Fq "CSP ping 2: success" "$work_dir/node17.log" || \
	fail "node 17 could not ping node 2 over $interface"
grep -Fq "hostname: kfsw-can-2" "$work_dir/node17.log" || \
	fail "the remote identity did not arrive over $interface"
grep -Fq '2:board_uid = ' "$work_dir/node17.log" || \
	fail "a remote string parameter was not readable over $interface"
grep -Fq "2:board_node_id = 2" "$work_dir/node17.log" || \
	fail "a remote scalar parameter was not readable over $interface"
grep -Fq "CAN CSP test: PASS" "$work_dir/node17.log" || \
	fail "comms can test did not pass over $interface"
grep -Fq "bitrate: " "$work_dir/node17.log" || fail "comms can info did not report the bitrate"

# The CAN interface has to show traffic in both directions on both nodes.
for log_file in node2.log node17.log; do
	if ! grep -Eq '^CAN addr=[0-9]+/[0-9]+ default=(yes|no) tx=[1-9][0-9]* rx=[1-9][0-9]*' \
		"$work_dir/$log_file"; then
		fail "${log_file%.log} did not carry traffic on its CAN interface"
	fi
done

# libcsp's own counters, which is what a framing or buffer problem shows up in.
for log_file in node2.log node17.log; do
	grep -Fq "last_can_error=0 (none)" "$work_dir/$log_file" || \
		fail "${log_file%.log} reported a CAN framing error"
	grep -Fq "buffer_out=0 conn_out=0 conn_ovf=0 conn_noroute=0 invalid_reply=0" \
		"$work_dir/$log_file" || \
		fail "${log_file%.log} reported a libcsp error counter"
done

cat "$work_dir/node2.log"
cat "$work_dir/node17.log"
echo "CAN RESULT: PASS"
