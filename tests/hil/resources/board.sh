#!/usr/bin/env bash

hil_probe_console() {
	[[ -n "$2" && "$1" == /dev/serial/by-id/*_"$2"-if* && -c "$1" ]]
}

hil_console_for_probe() {
	local probe="$1" console="$2"
	if [[ -z "${KFSW_HIL_SHAPE:-}" ]]; then
		local ports=(/dev/serial/by-id/*_"$probe"-if02)
		[[ ${#ports[@]} == 1 ]] || return 1
		console="${ports[0]}"
	fi
	hil_probe_console "$console" "$probe" || return 1
	printf '%s' "$console"
}

# A named run has already paired the console with its probe. Standalone
# measurements also support the older console setting and target default.
hil_l496_console() {
	if [[ -n "${KFSW_HIL_SHAPE:-}" ]]; then
		printf '%s' "${KFSW_DEBUG_SERIAL:?missing preflight console}"
		return
	fi
	local console="${KFSW_NUCLEO_CONSOLE:-${KFSW_DEBUG_SERIAL:-${KFSW_SERIAL:-}}}"
	if [[ -z "$console" ]]; then
		# shellcheck source=/dev/null
		source "$1/config/targets/nucleo_l496zg.env"
		console="${KFSW_SERIAL:-}"
	fi
	printf '%s' "$console"
}

# Keep private bus settings, but stop before using a different device from
# the one selected by the caller.
hil_load_can_bench() {
	local name
	local -A selected=()
	for name in KFSW_HIL_SHAPE KFSW_CAN_INTERFACE KFSW_STLINK_SERIAL KFSW_L496_STLINK \
		KFSW_F746_STLINK KFSW_DEBUG_SERIAL KFSW_F746_DEBUG_SERIAL; do
		[[ -z "${!name:-}" ]] || selected[$name]="${!name}"
	done
	set -a
	# shellcheck source=/dev/null
	source "$1"
	set +a
	for name in "${!selected[@]}"; do
		if [[ "${!name:-}" != "${selected[$name]}" ]]; then
			echo "ERROR: $1 changes the selected $name" >&2
			return 1
		fi
	done
}

# Erase and install must address the same probe, including on a multi-board bench.
hil_l496_openocd() {
	openocd -f "$KFSW_ROOT/zephyr/boards/st/nucleo_l496zg/support/openocd.cfg" \
		-c "adapter serial ${KFSW_STLINK_SERIAL:?missing ST-LINK serial}" \
		-c "init" -c "reset halt" "$@" -c "shutdown"
}

# Callers consume the board settings, flash layout and failure reason.
# shellcheck disable=SC2034
hil_board() {
	local board="$1" composition="$2" serial probe profiles
	local repo
	repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
	hil_board_reason=""
	case "$board" in
	nucleo_l496zg)
		serial="${KFSW_DEBUG_SERIAL:-${KFSW_SERIAL:-}}"
		probe="${KFSW_L496_STLINK:-${KFSW_STLINK_SERIAL:-}}"
		;;
	nucleo_f746zg)
		serial="${KFSW_F746_DEBUG_SERIAL:-}"
		probe="${KFSW_F746_STLINK:-}"
		;;
	*) hil_board_reason="$board is not on this bench"; return 1 ;;
	esac

	source "$repo/tools/_common.sh" "$board"
	# _common.sh fills KFSW_SERIAL from the bench environment, which names the
	# L4; every other board has to say which device is its own.
	case "$board" in
	nucleo_l496zg) hil_board_debug="${serial:-${KFSW_SERIAL:-}}" ;;
	*) hil_board_debug="$serial" ;;
	esac
	KFSW_STLINK_SERIAL="${probe:-$KFSW_STLINK_SERIAL}"
	profiles="$KFSW_REPO_DIR/config/profiles"
	hil_board_conf=""
	hil_board_overlay=""
	hil_board_boot_overlay=""
	hil_board_openocd=""
	case "$board:$composition" in
	nucleo_l496zg:fwu-can-acceptance) ;;
	nucleo_l496zg:limits-can | nucleo_l496zg:limits-links | nucleo_l496zg:fbo-can)
		hil_board_conf="$profiles/nucleo-can.conf;$profiles/nucleo-$composition.conf"
		hil_board_overlay="$profiles/nucleo-can.overlay"
		;;
	nucleo_l496zg:scrub)
		hil_board_conf="$profiles/nucleo-mcuboot.conf;$profiles/nucleo-mcuboot-fwu.conf"
		hil_board_boot_overlay="$profiles/nucleo-mcuboot-flash.overlay"
		hil_board_overlay="$hil_board_boot_overlay;$profiles/nucleo-mcuboot.overlay;$profiles/nucleo-mcuboot-fwu.overlay"
		hil_board_openocd="$KFSW_ROOT/zephyr/boards/st/$board/support/openocd.cfg"
		FLASH_BASE=0x08000000
		SLOT0_ADDR=0x08010000
		SLOT_SIZE=360448
		HEADER_SIZE=0x200
		ALIGN=8
		;;
	nucleo_f746zg:*)
		hil_board_reason="$board has no filesystem composition (limits, FBO and FTP are not built); $composition is unsupported"
		[[ "$composition" != scrub ]] || hil_board_reason="$board has no scrub MCUboot layout or persistent reference composition"
		return 1
		;;
	*) hil_board_reason="no $composition composition for $board"; return 1 ;;
	esac
	if [[ "$hil_board_debug" != /dev/serial/by-id/* || ! -e "$hil_board_debug" ]]; then
		hil_board_reason="$board is not on this bench: debug serial must name a present /dev/serial/by-id device"
		return 1
	fi
	if [[ -z "$KFSW_STLINK_SERIAL" ]]; then
		hil_board_reason="$board has no flash probe serial"
		return 1
	fi
}
