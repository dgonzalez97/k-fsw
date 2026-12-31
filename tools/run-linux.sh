#!/usr/bin/env bash
set -Eeuo pipefail

node=1

if [[ "${1:-}" == "--node" ]]; then
    if [[ $# -lt 2 ]]; then
        echo "ERROR: --node requires address 1 or 2"
        exit 1
    fi

    node="$2"
    shift 2
fi

build_dir="${KFSW_BUILD_DIR:-}"
source "$(dirname "$0")/_common.sh" linux
# shellcheck source=tests/csp-version.sh
source "$KFSW_REPO_DIR/tests/csp-version.sh"
case "$node" in
	1)
		image=linux
		build_command=("$KFSW_REPO_DIR/tools/kfsw-linux" build)
		;;
	2)
		image=tests/linux-node2
		build_command=("$KFSW_REPO_DIR/tests/build-linux-node2.sh")
		;;
	*)
		echo "ERROR: supported Linux CSP nodes are 1 and 2"
		exit 1
		;;
esac

KFSW_BUILD_DIR="${build_dir:-${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/$image$csp_suffix}"
executable="$KFSW_BUILD_DIR/zephyr/zephyr.exe"

if [[ ! -x "$executable" ]]; then
    echo "ERROR: KFSW-Linux executable missing: $executable"
    if [[ -n "$build_dir" ]]; then
        echo "Check KFSW_BUILD_DIR or rebuild the requested profile in that directory."
        exit 1
    fi
    printf 'Run: KFSW_BUILD_DIR=%q KFSW_CSP_VERSION=%s' "$KFSW_BUILD_DIR" "$csp_version"
    printf ' %q' "${build_command[@]}"
    printf '\n'
    exit 1
fi

has_flash_path=false
for argument in "$@"; do
	if [[ "$argument" == -flash=* ]]; then
		has_flash_path=true
		break
	fi
done

flash_arguments=()
if ! $has_flash_path; then
	flash_arguments+=("-flash=$KFSW_BUILD_DIR/kfsw-storage.bin")
fi

exec "$executable" "${flash_arguments[@]}" "$@"
