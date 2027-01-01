#!/usr/bin/env bash
set -Eeuo pipefail

KFSW_COMMON_FILE="$(readlink -f "${BASH_SOURCE[0]}")"

KFSW_TOOLS_DIR="$(dirname "$KFSW_COMMON_FILE")"
KFSW_REPO_DIR="$(dirname "$KFSW_TOOLS_DIR")"

# The workspace is where west keeps its configuration, found by walking up, and
# not simply the parent directory. A git worktree of this repository is a
# different checkout in a different place, and resolving the application from
# the parent would build the main checkout while claiming to build this one.
KFSW_ROOT="$KFSW_REPO_DIR"
while [[ "$KFSW_ROOT" != "/" && ! -d "$KFSW_ROOT/.west" ]]; do
    KFSW_ROOT="$(dirname "$KFSW_ROOT")"
done
if [[ "$KFSW_ROOT" == "/" ]]; then
    KFSW_ROOT="$(dirname "$KFSW_REPO_DIR")"
fi

KFSW_TARGET="${1:-$(<"$KFSW_REPO_DIR/config/default-target")}"

KFSW_TARGET_FILE="$KFSW_REPO_DIR/config/targets/${KFSW_TARGET}.env"

if [[ ! -f "$KFSW_TARGET_FILE" ]]; then
    echo "ERROR: unsupported K-FSW target:"
    echo "  $KFSW_TARGET"
    exit 1
fi

# The selected target varies at runtime; no single profile covers all callers.
# shellcheck source=/dev/null
source "$KFSW_TARGET_FILE"

# Named HIL runs choose each probe and its console together in preflight.
# The generic ST-LINK serial belongs to the L496, even during an F746 build.
if [[ -n "${KFSW_HIL_SHAPE:-}" ]]; then
    case "$KFSW_TARGET" in
        nucleo_l496zg)
            KFSW_STLINK_SERIAL="${KFSW_L496_STLINK:-$KFSW_STLINK_SERIAL}"
            KFSW_SERIAL="${KFSW_DEBUG_SERIAL:-$KFSW_SERIAL}"
            ;;
        nucleo_f746zg)
            KFSW_STLINK_SERIAL="${KFSW_F746_STLINK:-$KFSW_STLINK_SERIAL}"
            KFSW_SERIAL="${KFSW_F746_DEBUG_SERIAL:-$KFSW_SERIAL}"
            ;;
    esac
fi

KFSW_VENV_DIR="${KFSW_VENV_DIR:-$KFSW_ROOT/.venv}"

if [[ -f "$KFSW_VENV_DIR/bin/activate" ]]; then
    source "$KFSW_VENV_DIR/bin/activate"
fi

if ! command -v west >/dev/null 2>&1; then
    echo "ERROR: west is not available. Activate the Zephyr environment first."
    exit 1
fi

export KFSW_TARGET
export KFSW_ROOT
export KFSW_REPO_DIR
export ZEPHYR_BASE="$KFSW_ROOT/zephyr"

if [[ -z "${ZEPHYR_SDK_INSTALL_DIR:-}" && \
      -d "$HOME/zephyr-sdk-1.0.1" ]]; then
    export ZEPHYR_SDK_INSTALL_DIR="$HOME/zephyr-sdk-1.0.1"
fi

if [[ -n "${ZEPHYR_SDK_INSTALL_DIR:-}" ]]; then
    export PATH="$ZEPHYR_SDK_INSTALL_DIR/gnu/arm-zephyr-eabi/bin:$PATH"
fi

export KFSW_BUILD_DIR="${KFSW_BUILD_DIR:-${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/$KFSW_TARGET}"

# Flash the board this target names. With two probes attached openocd takes the
# first it finds, which is a coin flip over which board gets the image, so a
# target profile that has an ST-Link names it and this passes it on.
kfsw_west_flash()
{
    local flash_args=("$@")

    if [[ -n "${KFSW_STLINK_SERIAL:-}" ]]; then
        flash_args+=(--cmd-pre-init "adapter serial $KFSW_STLINK_SERIAL")
    fi

    west flash "${flash_args[@]}"
}

# Keep CI at half the available CPUs. Limit local builds to two workers to
# bound memory use even on many-core hosts. An explicit count or 0 wins.
if [[ -z "${KFSW_JOBS:-}" ]]; then
	KFSW_JOBS="$(( $(nproc 2>/dev/null || echo 2) / 2 ))"
	[[ "$KFSW_JOBS" -ge 1 ]] || KFSW_JOBS=1
	case "${CI:-}" in
		''|0|false) [[ "$KFSW_JOBS" -le 2 ]] || KFSW_JOBS=2 ;;
	esac
fi
if [[ ! "$KFSW_JOBS" =~ ^(0|[1-9][0-9]*)$ ]]; then
	echo "ERROR: KFSW_JOBS must be a positive integer or 0 for automatic scheduling" >&2
	exit 2
fi
export KFSW_JOBS
if [[ "$KFSW_JOBS" != "0" ]]; then
	export CMAKE_BUILD_PARALLEL_LEVEL="$KFSW_JOBS"
fi

mkdir -p "${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}"

cd "$KFSW_ROOT"
