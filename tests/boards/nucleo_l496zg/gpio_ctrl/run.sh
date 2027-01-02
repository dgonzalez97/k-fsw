#!/usr/bin/env bash
# Run only on a dedicated, idle NUCLEO. The final reset spends a boot attempt.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../../../.." && pwd)"
source "$repo/tests/hil/shapes.sh"
: "${KFSW_DEBUG_SERIAL:?set the L496 ST-Link console by-id path}"
: "${KFSW_L496_STLINK:?set the matching probe serial}"
out="${KFSW_OUTPUT_ROOT:-$(dirname "$repo")/build}/hil/gpio-ctrl"

west build -b nucleo_l496zg -d "$out" "$here" -o="-j${KFSW_JOBS:-2}" -- \
	-DEXTRA_CONF_FILE="$repo/config/profiles/nucleo-button-test.conf"
kfsw_lock_fixture GPIO
export KFSW_HIL_LOCK_FD
python3 "$here/run.py" "$out/zephyr" "$KFSW_DEBUG_SERIAL" "$KFSW_L496_STLINK"
