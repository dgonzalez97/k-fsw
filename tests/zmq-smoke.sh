#!/usr/bin/env bash
set -Eeuo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
if ! command -v pkg-config >/dev/null || ! pkg-config --exists libzmq; then
    echo 'ZMQ SMOKE: NOT RUN (libzmq development package/pkg-config missing; CI does not install libzmq)'
    exit 0
fi
source "$repo/tools/_common.sh" linux
source "$repo/tests/csp-version.sh"
output="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/tests/zmq$csp_suffix"
mkdir -p "$output"
# Suppress the pinned host build's unrelated unused CAN parameter warning.
cmake -S "$KFSW_ROOT/kfsw-comms/third_party/libcsp" -B "$output/proxy" \
    -DBUILD_SHARED_LIBS=OFF -DCSP_REPRODUCIBLE_BUILDS=ON \
    -DCMAKE_C_FLAGS=-Wno-unused-parameter
cmake --build "$output/proxy" --target zmqproxy -j "${KFSW_JOBS:-8}"
for node in 1 2; do
    conf="$repo/config/profiles/linux-zmq.conf;$repo/tests/config/param-fixtures.conf"
    [[ "$node" != 2 ]] || conf="$conf;$repo/tests/config/linux-node2.conf"
    KFSW_BUILD_DIR="$output/node$node" KFSW_EXTRA_CONF_FILE="$(csp_conf_list "$conf")" \
        "$repo/tools/build.sh" linux
done
"${KFSW_PYTHON:-python3}" "$repo/tests/zmq-smoke.py" \
    --node1 "$output/node1/zephyr/zephyr.exe" \
    --node2 "$output/node2/zephyr/zephyr.exe" \
    --proxy "$output/proxy/examples/zmqproxy" --output "$output/run"
