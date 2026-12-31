#!/usr/bin/env bash
# Give the board three boot attempts before a case that may restart it.
#
# Every restart without a ground feed counts toward Golden, so the resets of
# earlier cases could start the recovery image in the middle of this one.
#
#   KFSW_DEBUG_SERIAL=/dev/serial/by-id/... tests/hil/resources/refill-attempts.sh
set -Eeuo pipefail

source "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../../../tools/_common.sh" nucleo_l496zg

serial="${KFSW_DEBUG_SERIAL:-$KFSW_SERIAL}"
if [[ "$serial" != /dev/serial/by-id/* || ! -e "$serial" ]]; then
	echo "REFILL ATTEMPTS: NOT RUN - no board console at $serial"
	exit 1
fi

log="$(mktemp)"
settings="$(stty -F "$serial" -g)"
reader=""
cleanup() {
	[[ -z "$reader" ]] || kill "$reader" 2>/dev/null || true
	wait 2>/dev/null || true
	stty -F "$serial" "$settings" 2>/dev/null || true
	rm -f -- "$log"
}
trap cleanup EXIT

stty -F "$serial" "$KFSW_SERIAL_BAUD" cs8 -cstopb -parenb -crtscts raw -echo
timeout 30 cat "$serial" >"$log" &
reader=$!
sleep 0.3

# The first line can be lost behind characters left on the prompt.
for _ in 1 2 3; do
	printf '\r\ngolden attempts 3\r\n' >"$serial"
	for _ in {1..20}; do
		if grep -aq 'attempts left: 3 of' "$log"; then
			echo "REFILL ATTEMPTS: three attempts left"
			exit 0
		fi
		if grep -aqE 'golden: command not found|attempts: wrong|Subcommands:' "$log"; then
			echo "REFILL ATTEMPTS: this image does not count restarts"
			exit 0
		fi
		sleep 0.1
	done
done
echo "REFILL ATTEMPTS: FAIL - the board did not confirm; it said:"
tail -n 5 "$log"
exit 1
