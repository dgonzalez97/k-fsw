#!/usr/bin/env bash
# Delete the board's saved parameter snapshot, so a case starts from the
# compiled defaults of the image it flashes.
#
# Autosave stores every persistent value after one change, the route table
# included. An image built for the CAN bench then takes the serial routes an
# earlier image left behind, and answers the ground node on the wrong link.
#
#   KFSW_DEBUG_SERIAL=/dev/serial/by-id/... tests/hil/resources/clear-parameters.sh
set -Eeuo pipefail

source "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../../../tools/_common.sh" nucleo_l496zg

serial="${KFSW_DEBUG_SERIAL:-$KFSW_SERIAL}"
if [[ "$serial" != /dev/serial/by-id/* || ! -e "$serial" ]]; then
	echo "CLEAR PARAMETERS: NOT RUN - no board console at $serial"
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
	printf '\r\nparam clear\r\n' >"$serial"
	for _ in {1..20}; do
		if grep -aq 'Parameter snapshot clear: PASS' "$log"; then
			echo "CLEAR PARAMETERS: snapshot deleted"
			exit 0
		fi
		sleep 0.1
	done
done
echo "CLEAR PARAMETERS: FAIL - the board did not confirm; it said:"
tail -n 5 "$log"
exit 1
