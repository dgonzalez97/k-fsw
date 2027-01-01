#!/usr/bin/env bash
set -Eeuo pipefail

source "$(dirname "$0")/_common.sh" "${1:-}"

if [[ ! -f "$KFSW_BUILD_DIR/zephyr/zephyr.elf" ]]; then
    "$KFSW_REPO_DIR/tools/build.sh" "$KFSW_TARGET"
fi

echo
echo "============================================================"
echo " K-FSW FLASH"
echo "============================================================"

kfsw_west_flash \
    -d "$KFSW_BUILD_DIR" \
    --runner "${KFSW_FLASH_RUNNER:-openocd}"
