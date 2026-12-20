#!/usr/bin/env bash
set -Eeuo pipefail

KFSW_TARGET="${1:-nucleo_l496zg}"

source "$(dirname "$0")/../tools/_common.sh" "$KFSW_TARGET"

capture_file="$(mktemp)"
capture_pid=""
bootloader_file="$(mktemp)"

cleanup()
{
    if [[ -n "$capture_pid" ]]; then
        kill "$capture_pid" 2>/dev/null || true
        wait "$capture_pid" 2>/dev/null || true
    fi

    rm -f "$capture_file" "$bootloader_file"
}

trap cleanup EXIT

ceiling="${KFSW_BOOT_CEILING_MS:-2000}"
if [[ ! "$ceiling" =~ ^[1-9][0-9]{0,8}$ ]]; then
    echo "FAIL: KFSW_BOOT_CEILING_MS must be a whole number of milliseconds: $ceiling"
    exit 1
fi

echo
echo "============================================================"
echo " K-FSW HARDWARE-IN-THE-LOOP SMOKE TEST"
echo "============================================================"
echo

echo "[1/5] ST-LINK"

if ! lsusb | grep -q "$KFSW_STLINK_USB_ID"; then
    echo "HIL RESULT: NOT RUN - $KFSW_STLINK_USB_ID not visible."
    exit 0
fi

echo "PASS"

echo
echo "[2/5] Serial"

if [[ ! -e "$KFSW_SERIAL" ]]; then
    echo "HIL RESULT: NOT RUN - $KFSW_SERIAL missing."
    exit 0
fi

echo "PASS"

echo
echo "[3/5] Build"

flash_args=()
image_dir=zephyr
if [[ "$KFSW_TARGET" == nucleo_l496zg ]]; then
    support="$ZEPHYR_BASE/boards/st/nucleo_l496zg/support"
    if ! openocd -s "$support" -f "$support/openocd.cfg" \
        -c "adapter serial $KFSW_STLINK_SERIAL" \
        -c "init" -c "halt" \
        -c "dump_image $bootloader_file 0x08000000 0x10000" \
        -c "resume" -c "shutdown"; then
        echo "FAIL: cannot read the bootloader area; no image was flashed."
        exit 1
    fi
    if [[ "$(wc -c <"$bootloader_file")" -ne 65536 ]]; then
        echo "FAIL: incomplete bootloader read; no image was flashed."
        exit 1
    fi
    if grep -aqF 'Booting MCUboot' "$bootloader_file"; then
        if [[ -z "${KFSW_MCUBOOT_KEY:-}" || ! -r "$KFSW_MCUBOOT_KEY" ]]; then
            echo "FAIL: MCUboot detected; set KFSW_MCUBOOT_KEY to its readable signing key."
            exit 1
        fi
        profiles="$KFSW_REPO_DIR/config/profiles"
        KFSW_BUILD_DIR="$KFSW_BUILD_DIR/boot-smoke-signed"
        export KFSW_BUILD_DIR
        echo "Boot image: signed application; MCUboot banner found in the bootloader area."
        KFSW_SYSBUILD=1 KFSW_PRISTINE=always \
            KFSW_EXTRA_CONF_FILE="$profiles/nucleo-mcuboot.conf;$profiles/nucleo-mcuboot-fwu.conf" \
            KFSW_EXTRA_DTC_OVERLAY_FILE="$profiles/nucleo-mcuboot-flash.overlay;$profiles/nucleo-mcuboot.overlay;$profiles/nucleo-mcuboot-fwu.overlay" \
            KFSW_MCUBOOT_DTC_OVERLAY_FILE="$profiles/nucleo-mcuboot-flash.overlay" \
            "$KFSW_REPO_DIR/tools/build.sh" "$KFSW_TARGET"
        flash_args+=(--domain app)
        image_dir=app/zephyr
    else
        echo "Boot image: plain application; no MCUboot banner in the bootloader area."
        KFSW_PRISTINE=always "$KFSW_REPO_DIR/tools/build.sh" "$KFSW_TARGET"
    fi
else
    echo "Boot image: plain application; no MCUboot composition for $KFSW_TARGET."
    "$KFSW_REPO_DIR/tools/build.sh" "$KFSW_TARGET"
fi

# The image's own configuration says which start-up lines it has to print.
image_config="$KFSW_BUILD_DIR/$image_dir/.config"
board_target="$(sed -n 's/^CONFIG_BOARD_TARGET="\(.*\)"$/\1/p' "$image_config" || true)"
if [[ -z "$board_target" ]]; then
    echo "FAIL: no CONFIG_BOARD_TARGET in $image_config; no image was flashed."
    exit 1
fi
watchdog_expected=0
storage_expected=0
if grep -qx 'CONFIG_KFSW_WATCHDOG_AUTO_START=y' "$image_config"; then
    watchdog_expected=1
fi
if grep -qx 'CONFIG_KFSW_STORAGE=y' "$image_config"; then
    storage_expected=1
fi

echo
echo "[4/5] Start serial capture BEFORE reset"

stty -F "$KFSW_SERIAL" \
    "$KFSW_SERIAL_BAUD" \
    cs8 \
    -cstopb \
    -parenb \
    raw \
    -echo

timeout 15s cat "$KFSW_SERIAL" >"$capture_file" &
capture_pid=$!

sleep 0.25

echo
echo "[5/5] Flash / reset / boot"

kfsw_west_flash \
    -d "$KFSW_BUILD_DIR" \
    --runner openocd "${flash_args[@]}"

sleep 2

kill "$capture_pid" 2>/dev/null || true
wait "$capture_pid" 2>/dev/null || true
capture_pid=""

echo
echo "================ SERIAL ================="
cat "$capture_file"
echo "========================================="
echo

# Colour codes and carriage returns are console formatting, not evidence. Line
# noise at reset is not valid UTF-8, so match bytes.
export LC_ALL=C
sed -i -e $'s/\x1b\\[[0-9;]*[A-Za-z]//g' -e 's/\r//g' "$capture_file"

fail()
{
    echo "HIL RESULT: FAIL"
    printf '  [x] %s\n' "$@"
    exit 1
}

# The banner says which board answered. Two boards are on this bench and they
# are not the same composition, so @BOOT alone does not say this one booted.
answered="$(sed -n 's/.*@BOOT .*board=\([^ ]*\).*/\1/p' "$capture_file" | sort -u)"
if [[ "$answered" != "$board_target" ]]; then
    fail "${answered:-nothing} answered on $KFSW_SERIAL, expected $board_target"
fi

# One start-up prints each of these lines once, in this order. A second banner
# or marker means the board restarted, and lines from two boots do not show
# that either one completed.
#
# The storage and boot-record work runs before any service, and an assert
# there halts a core that nothing else can recover: the ground watchdog needs a
# running node and the boot budget needs a restart. So the hardware watchdog
# has to be armed before it, not after the services as it once was.
errors=()
passed=()
last_line=0
last_label="the start of the capture"

expect()
{
    local wanted="$1" label="$2" text="$3" lines
    mapfile -t lines < <(grep -naF -- "$text" "$capture_file" | cut -d: -f1)
    if [[ "${#lines[@]}" != "$wanted" ]]; then
        errors+=("$label: seen ${#lines[@]} times, expected $wanted")
    elif [[ "$wanted" == 1 ]]; then
        if (( lines[0] <= last_line )); then
            errors+=("$label came before $last_label")
        fi
        last_line="${lines[0]}"
        last_label="$label"
        passed+=("$label")
    fi
}

expect 1 "Zephyr banner" "*** Booting Zephyr OS"
expect "$watchdog_expected" "watchdog armed" "Watchdog armed"
expect "$storage_expected" "storage mounted" "Storage mounted at"
expect 1 "@BOOT" "@BOOT"
expect 1 "@READY" "@READY"

# The board stamps how long it took, so report it rather than only that it
# arrived. A ceiling turns it from a note into a number that can regress.
ready_ms="$(sed -nE 's/.*@READY uptime_ms=(0|[1-9][0-9]{0,8})[[:space:]]*$/\1/p' "$capture_file")"
if [[ ! "$ready_ms" =~ ^[0-9]+$ ]]; then
    errors+=("@READY has no valid uptime_ms")
elif (( ready_ms > ceiling )); then
    errors+=("ready in ${ready_ms} ms, over the ${ceiling} ms ceiling")
fi

if [[ "${#errors[@]}" != 0 ]]; then
    fail "${errors[@]}"
fi

echo "HIL RESULT: PASS"
printf '  [ok] %s\n' "${passed[@]}"
echo "  [ok] ready in ${ready_ms} ms, ceiling ${ceiling} ms"
[[ "$watchdog_expected" == 1 ]] || echo "  [ok] this composition arms no watchdog"
[[ "$storage_expected" == 1 ]] || echo "  [ok] this composition mounts no storage"
