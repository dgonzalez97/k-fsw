#!/usr/bin/env bash
# The bench shapes, defined once, used by run.sh and preflight.sh.
#
# A shape answers one question: with what is on the desk right now, which
# scenarios can run? Tags alone do not answer it, because a tag like `nucleo`
# sits on tests that also need a CAN transceiver or a second serial adapter.

# shellcheck disable=SC2034

KFSW_SHAPES=(software terminal board board-uart board-can radio)

# The board suite passes its open descriptor only to the nested shape runner.
# Recheck the file and take the lock even for an inherited descriptor. flock
# on the same open file description preserves the parent process's lock.
kfsw_lock_fixture() {
	local label="$1" status
	local file="${KFSW_HIL_LOCK_FILE:-${XDG_CACHE_HOME:-$HOME/.cache}/kfsw/hil.lock}"
	if ! command -v flock >/dev/null 2>&1; then
		echo "$label: flock is required to lock the fixture" >&2
		return 1
	fi
	# board.sh changes to the west workspace. run.sh keeps the caller's directory.
	if [[ "$file" != /* ]]; then
		echo "$label: expected an absolute fixture lock path ($file)" >&2
		return 1
	fi
	if [[ -L "$file" || ( -e "$file" && ! -f "$file" ) ]]; then
		echo "$label: expected a regular fixture lock file ($file)" >&2
		return 1
	fi
	if [[ -z "${KFSW_HIL_LOCK_FD:-}" ]]; then
		mkdir -p -- "$(dirname -- "$file")"
		exec {KFSW_HIL_LOCK_FD}>>"$file"
	fi
	if [[ ! "$KFSW_HIL_LOCK_FD" =~ ^[0-9]+$ || ! /dev/fd/$KFSW_HIL_LOCK_FD -ef "$file" ]]; then
		echo "$label: invalid fixture lock descriptor ($file)" >&2
		return 1
	fi
	flock -n -E 75 "$KFSW_HIL_LOCK_FD" || {
		status=$?
		if [[ "$status" -eq 75 ]]; then
			echo "$label: fixture busy ($file)" >&2
		else
			echo "$label: cannot lock fixture ($file)" >&2
		fi
		return "$status"
	}
}

kfsw_shape_needs() {
	case "$1" in
	software) echo "hosted images, socat and tmux; optional host tools and vcan0" ;;
	terminal) echo "tmux and the robot-terminal-runner submodule" ;;
	board) echo "a NUCLEO-L496ZG on its ST-LINK debug UART" ;;
	board-uart) echo "NUCLEO-L496ZG and FTDI, plus the F746 ST-LINK for the F746 link test" ;;
	board-can) echo "L496 with a CAN transceiver and host CAN adapter, plus F746 for mesh and FTDI for two-link limits" ;;
	radio) echo "a pair of Holybro radios, one on the board and one on the host" ;;
	*) return 1 ;;
	esac
}

kfsw_shape_covers() {
	case "$1" in
	software) echo "every scenario that needs no hardware" ;;
	terminal) echo "operator-style shell sessions against the Linux image" ;;
	board) echo "boot and readiness, the clock and the reset note across a reset, parameter tables, the image scrub against real flash" ;;
	board-uart) echo "CSP over the L496 and F746 physical UARTs, telemetry capture, the echo benchmark, command retries" ;;
	board-can) echo "CSP over CAN, firmware update with both slots read back, procedures and the time-tagged queue, and a limit released on two links" ;;
	radio) echo "the raw and CSP links, firmware update over the radio, beacons" ;;
	*) return 1 ;;
	esac
}

# Robot ORs all includes. Excluding the complement keeps later --include
# options within the selected bench, even when passed via ROBOT_OPTIONS.
kfsw_shape_selection() {
	case "$1" in
	software)
		echo "--exclude physical"
		;;
	terminal)
		echo "--exclude NOTterminal --exclude physical"
		;;
	board)
		# Every physical NUCLEO test that needs no second device.
		echo "--exclude NOTphysicalANDnucleo --exclude can --exclude uart --exclude fwu --exclude holybro"
		;;
	board-uart)
		echo "--exclude NOTphysical --exclude NOTuartORdiagnosticsORfirmware-batches --exclude holybro --exclude can"
		;;
	board-can)
		echo "--exclude NOTphysicalANDcan"
		;;
	radio)
		echo "--exclude NOTphysicalANDholybro"
		;;
	*)
		return 1
		;;
	esac
}
