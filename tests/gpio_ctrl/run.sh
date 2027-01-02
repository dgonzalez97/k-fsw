#!/usr/bin/env bash
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(dirname "$(dirname "$here")")"
out="${KFSW_OUTPUT_ROOT:-$(dirname "$repo")/build}/tests"
for map in original remap; do
	export KFSW_BUILD_DIR="$out/gpio-$map"
	export KFSW_EXTRA_CONF_FILE="$here/app.conf"
	export KFSW_EXTRA_DTC_OVERLAY_FILE="$here/app.overlay"
	if [[ "$map" == remap ]]; then
		KFSW_EXTRA_DTC_OVERLAY_FILE+=";$here/remap.overlay"
	fi
	export KFSW_CMAKE_ARGS="-DEXTRA_ZEPHYR_MODULES=$here"
	"$repo/tools/build.sh" linux
	python3 "$here/check.py" "$KFSW_BUILD_DIR/zephyr"
done
