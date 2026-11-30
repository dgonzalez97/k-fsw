#!/usr/bin/env bash
set -Eeuo pipefail
repo_dir="$(readlink -f "$(dirname "$0")/..")"
source "$repo_dir/tests/csp-version.sh"
source "$repo_dir/tools/_common.sh" linux
build_root="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/tests/warm-roles$csp_suffix"
for target in native_sim/native/64 nucleo_l496zg; do
	target_dir="${target//\//_}"
	for core in a b; do
		west build -p always -b "$target" "$repo_dir/tests/warm_roles" \
			-d "$build_root/$target_dir-$core" -- \
			"-DEXTRA_CONF_FILE=$(csp_conf_list "$repo_dir/tests/warm_roles/core-$core.conf")" \
			"-DUSER_CACHE_DIR=${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/cache"
	done
done
echo "WARM BUILD RESULT: PASS (native_sim and NUCLEO, A/B software fixtures)"
