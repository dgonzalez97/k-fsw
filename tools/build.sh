#!/usr/bin/env bash
set -Eeuo pipefail

usage() {
	cat <<'EOF'
Usage: tools/build.sh [target] [--profile NAME]... [--semihost]
       tools/build.sh --list-targets
       tools/build.sh --list-profiles
       tools/build.sh --help

The default target is set in config/default-target.
  --list-targets   List target names without building.
  --profile NAME   Append config/profiles/NAME.conf and its matching .overlay
                   when present. Use each name once, in order.
                   Check target compatibility before building.
  --list-profiles  Show available fragments without building.
  --semihost  Append the debug-only full-text log mirror profile (default off).
              Requires a supported Cortex-M composition and OpenOCD semihosting
              enabled before execution. Supported targets: nucleo_l496zg,
              nucleo_f746zg, frdm_k64f.
EOF
}

KFSW_TARGET=""
semihost=false
tools_dir="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"
profile_dir="$(dirname "$tools_dir")/config/profiles"
if [[ $# == 1 && "$1" == --list-targets ]]; then
	for file in "$tools_dir"/../config/targets/*.env; do
		name="${file##*/}"
		printf '%s\n' "${name%.env}"
	done
	exit 0
fi
if [[ $# == 1 && "$1" == --list-profiles ]]; then
	for file in "$profile_dir"/*.conf; do
		name="${file##*/}"
		name="${name%.conf}"
		if [[ -f "$profile_dir/$name.overlay" ]]; then
			printf '%s + overlay\n' "$name"
		else
			printf '%s\n' "$name"
		fi
	done
	exit 0
fi

source "$tools_dir/_profiles.sh"
profiles=()
argc=$#
while (( $# )); do
	arg="$1"
	shift
	case "$arg" in
		--list-profiles|--list-targets)
			echo "ERROR: $arg must be used alone" >&2
			exit 2
			;;
		--profile)
			kfsw_check_profile "$profile_dir" "${1:-}" "${profiles[@]}" || exit 2
			profiles+=("$1")
			shift
			;;
		--help)
			if [[ "$argc" != 1 ]]; then
				echo "ERROR: --help must be used alone" >&2
				exit 2
			fi
			usage
			exit 0
			;;
		--semihost)
			if $semihost; then
				echo "ERROR: duplicate --semihost" >&2
				exit 2
			fi
			semihost=true
			;;
		-*)
			echo "ERROR: unknown option: $arg" >&2
			usage >&2
			exit 2
			;;
		*)
			if [[ -n "$KFSW_TARGET" || ! "$arg" =~ ^[a-zA-Z0-9_]+$ ]]; then
				echo "ERROR: expected one target name: $arg" >&2
				exit 2
			fi
			KFSW_TARGET="$arg"
			;;
	esac
done
KFSW_TARGET="${KFSW_TARGET:-$(<"$tools_dir/../config/default-target")}"
if $semihost && [[ " ${profiles[*]} " == *" log-semihost "* ]]; then
	echo "ERROR: duplicate profile log-semihost via --semihost" >&2
	exit 2
fi
if $semihost || [[ " ${profiles[*]} " == *" log-semihost "* ]]; then
	case "$KFSW_TARGET" in
		nucleo_l496zg|nucleo_f746zg|frdm_k64f) ;;
		*)
			echo "ERROR: --semihost is unsupported for target: $KFSW_TARGET (including --profile log-semihost)" >&2
			exit 2
			;;
	esac
fi
KFSW_PRISTINE="${KFSW_PRISTINE:-auto}"

case "$KFSW_PRISTINE" in
	auto|always|never)
		;;
	*)
		echo "ERROR: KFSW_PRISTINE must be auto, always, or never"
		exit 1
		;;
esac

explicit_build_dir="${KFSW_BUILD_DIR:-}"
source "$tools_dir/_common.sh" "$KFSW_TARGET"

# Keep a profile build out of the default target's CMake cache.
for name in "${profiles[@]}"; do
	[[ -n "$explicit_build_dir" ]] || KFSW_BUILD_DIR+="+$name"
	KFSW_EXTRA_CONF_FILE="${KFSW_EXTRA_CONF_FILE:+$KFSW_EXTRA_CONF_FILE;}$profile_dir/$name.conf"
	if [[ -f "$profile_dir/$name.overlay" ]]; then
		KFSW_EXTRA_DTC_OVERLAY_FILE="${KFSW_EXTRA_DTC_OVERLAY_FILE:+$KFSW_EXTRA_DTC_OVERLAY_FILE;}$profile_dir/$name.overlay"
	fi
done

if $semihost; then
	KFSW_EXTRA_CONF_FILE="${KFSW_EXTRA_CONF_FILE:+$KFSW_EXTRA_CONF_FILE;}$KFSW_REPO_DIR/config/profiles/log-semihost.conf"
fi

echo
echo "============================================================"
echo " K-FSW BUILD"
echo "============================================================"
echo "Target  : $KFSW_TARGET"
echo "Board   : $ZEPHYR_BOARD"
echo "Build   : $KFSW_BUILD_DIR"
echo "Pristine: $KFSW_PRISTINE"
echo

west_args=()
cmake_args=()
if [[ -n "${KFSW_OUTPUT_ROOT:-}" ]]; then
	cmake_args+=("-DUSER_CACHE_DIR=$KFSW_OUTPUT_ROOT/cache")
fi

# Pin the choice even if the user's west configuration enables sysbuild.
case "${KFSW_SYSBUILD:-0}" in
	0) west_args+=(--no-sysbuild) ;;
	1)
		if [[ -z "${KFSW_MCUBOOT_KEY:-}" ]]; then
			echo "ERROR: KFSW_SYSBUILD needs KFSW_MCUBOOT_KEY. Name the signing key explicitly."
			exit 1
		fi
		west_args+=(--sysbuild)
		;;
	*) echo "ERROR: KFSW_SYSBUILD must be 0 or 1" >&2; exit 2 ;;
esac

# West leaves omitted extras in CMake's cache. Clear stale values so a
# plain build after --semihost, for example, drops the debug sink.
cache="$KFSW_BUILD_DIR/CMakeCache.txt"
if [[ -n "${KFSW_EXTRA_CONF_FILE:-}" ]]; then
	west_args+=(--extra-conf "$KFSW_EXTRA_CONF_FILE")
elif [[ -f "$cache" ]] && grep -q '^EXTRA_CONF_FILE:' "$cache"; then
	cmake_args+=(-UEXTRA_CONF_FILE)
fi

if [[ -n "${KFSW_EXTRA_DTC_OVERLAY_FILE:-}" ]]; then
	west_args+=(--extra-dtc-overlay "$KFSW_EXTRA_DTC_OVERLAY_FILE")
elif [[ -f "$cache" ]] && grep -q '^EXTRA_DTC_OVERLAY_FILE:' "$cache"; then
	cmake_args+=(-UEXTRA_DTC_OVERLAY_FILE)
fi

# The bootloader image only gets the shared flash map overlay.
if [[ -n "${KFSW_MCUBOOT_DTC_OVERLAY_FILE:-}" ]]; then
	cmake_args+=("-Dmcuboot_EXTRA_DTC_OVERLAY_FILE=$KFSW_MCUBOOT_DTC_OVERLAY_FILE")
fi

if [[ -n "${KFSW_CONF_FILE:-}" ]]; then
	cmake_args+=("-DCONF_FILE=$KFSW_CONF_FILE")
fi

# Extra CMake definitions, separated by spaces, for analysis builds.
if [[ -n "${KFSW_CMAKE_ARGS:-}" ]]; then
	read -r -a extra_cmake_args <<<"$KFSW_CMAKE_ARGS"
	cmake_args+=("${extra_cmake_args[@]}")
fi

# An implicit MCUboot development key would be public.
if [[ -n "${KFSW_MCUBOOT_KEY:-}" ]]; then
	if [[ ! -r "$KFSW_MCUBOOT_KEY" ]]; then
		echo "ERROR: KFSW_MCUBOOT_KEY is set but not readable: $KFSW_MCUBOOT_KEY"
		exit 1
	fi
	cmake_args+=("-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"$KFSW_MCUBOOT_KEY\"")
fi

if [[ ${#cmake_args[@]} -gt 0 ]]; then
	west_args+=(-- "${cmake_args[@]}")
fi

exec west build \
    -p "$KFSW_PRISTINE" \
    -b "$ZEPHYR_BOARD" \
    "$KFSW_REPO_DIR/app" \
    -d "$KFSW_BUILD_DIR" \
	"${west_args[@]}"
