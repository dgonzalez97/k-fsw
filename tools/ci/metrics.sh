#!/usr/bin/env bash
set -Eeuo pipefail

source "$(dirname "$0")/../_common.sh" linux
KFSW_CI_DIR="$KFSW_TOOLS_DIR/ci"
out_dir="${KFSW_METRICS_OUT_DIR:-${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/metrics}"
mkdir -p "$out_dir"
work_dir="$(mktemp -d "${TMPDIR:-/tmp}/kfsw-metrics.XXXXXX")"
trap 'rm -rf -- "$work_dir"' EXIT

"$KFSW_TOOLS_DIR/build.sh" linux
executable="$KFSW_BUILD_DIR/zephyr/zephyr.exe"
printf '%s\n' 'status' 'resmon sample' |
    "$executable" --uart_stdinout --stop_at=2.0 --no-color \
        -flash="$work_dir/flash.bin" >"$out_dir/native.log" 2>&1
cp "$KFSW_BUILD_DIR/zephyr/.config" "$out_dir/native.config"
sha256sum "$executable" "$out_dir/native.config" >"$out_dir/image.sha256"
python3 "$KFSW_CI_DIR/metrics.py" --native-log "$out_dir/native.log" \
    --stack-image "$executable" --output "$out_dir/metrics.json"
echo "METRICS RESULT: PASS (report generated; inspect not measured fields)"
