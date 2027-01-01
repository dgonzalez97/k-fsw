#!/usr/bin/env bash
set -Eeuo pipefail

source "$(dirname "$0")/_common.sh" "${1:-}"

if [[ ! -f "$KFSW_BUILD_DIR/zephyr/zephyr.elf" ]]; then
    "$KFSW_REPO_DIR/tools/build.sh" "$KFSW_TARGET"
fi

west debugserver \
    -d "$KFSW_BUILD_DIR" \
    --runner openocd
