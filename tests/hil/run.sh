#!/usr/bin/env bash
set -Eeuo pipefail

KFSW_ROBOT_RUNNER="$(readlink -f "${BASH_SOURCE[0]}")"
KFSW_HIL_DIR="$(dirname "$KFSW_ROBOT_RUNNER")"
KFSW_TESTS_DIR="$(dirname "$KFSW_HIL_DIR")"
KFSW_REPO_DIR="$(dirname "$KFSW_TESTS_DIR")"
KFSW_WORKSPACE_ROOT="$(dirname "$KFSW_REPO_DIR")"
KFSW_TERMINAL_RUNNER="$KFSW_TESTS_DIR/platform/robot-terminal-runner"

# shellcheck source=tests/hil/shapes.sh
source "$KFSW_HIL_DIR/shapes.sh"

selection=()
shape=""
plan=false
if [[ "${1:-}" == --plan ]]; then
	plan=true
	shift
fi

# A bare name is a bench shape. CI can still pass Robot options directly.
if [[ $# -gt 0 && "$1" != -* ]]; then
	shape="$1"
	shift
	if ! kfsw_shape_needs "$shape" >/dev/null; then
		echo "ERROR: $shape is not a bench shape" >&2
		echo "Known: ${KFSW_SHAPES[*]}" >&2
		exit 2
	fi
	read -r -a selection <<<"$(kfsw_shape_selection "$shape")"
elif $plan; then
	echo "Usage: tests/hil/run.sh --plan SHAPE [--id ID] [--exclude TAG]" >&2
	exit 2
elif [[ $# -eq 0 ]]; then
	# Running every suite on a desk that cannot serve them wastes bench time,
	# so say what this one can do instead of trying everything.
	echo "Give a bench shape, or Robot options to pass through."
	echo "Use --plan SHAPE to list the selected tests offline."
	echo
	for shape in "${KFSW_SHAPES[@]}"; do
		printf '  %-12s %s\n' "$shape" "$(kfsw_shape_needs "$shape")"
	done
	echo
	echo "What this bench can run right now:"
	echo
	exec "$KFSW_HIL_DIR/preflight.sh"
fi

ids=()
options=()
while [[ $# -gt 0 ]]; do
	case "$1" in
	--plan)
		echo "ERROR: put --plan before the bench shape" >&2
		exit 2
		;;
	--id|--id=*)
		if [[ -z "$shape" || ( "$1" == --id && $# -lt 2 ) ]]; then
			echo "ERROR: --id requires a bench shape and a catalog ID" >&2
			exit 2
		fi
		[[ "$1" != --id ]] || shift
		ids+=("--id=${1#--id=}")
		;;
	*) options+=("$1") ;;
	esac
	shift
done
set -- "${options[@]}"

description_python="$KFSW_WORKSPACE_ROOT/.venv/bin/python"
[[ -x "$description_python" ]] || description_python=python3
if ! "$description_python" -c 'import robot, yaml' >/dev/null 2>&1; then
	echo "ERROR: Robot Framework is required (with PyYAML in $description_python)" >&2
	echo "Install: $description_python -m pip install -r $KFSW_HIL_DIR/requirements.txt" >&2
	exit 1
fi
description_modifier="$KFSW_REPO_DIR/tools/hil/test_descriptions.py"
description_catalog="$KFSW_HIL_DIR/catalog.yaml"
planner="$KFSW_REPO_DIR/tools/hil/plan.py"
unset KFSW_HIL_CASE_IDS
if $plan; then
	exec "$description_python" "$planner" "$shape" "${ids[@]}" "${selection[@]}" "$@"
fi

if [[ ! -f "$KFSW_TERMINAL_RUNNER/src/tmux_interaction_lib.py" ]]; then
	echo "ERROR: robot-terminal-runner submodule is not initialized"
	echo "Run: git -C $KFSW_REPO_DIR submodule update --init --recursive"
	exit 1
fi

export KFSW_REPO_DIR KFSW_HIL_SHAPE="$shape"
export PYTHONPATH="$KFSW_TERMINAL_RUNNER/src${PYTHONPATH:+:$PYTHONPATH}"
output_dir="${KFSW_ROBOT_OUT_DIR:-${KFSW_OUTPUT_ROOT:-$KFSW_WORKSPACE_ROOT/build}/robot}"
mapfile -d '' -t checked < <("$description_python" "$planner" "$shape" --check-run \
	"${ids[@]}" --outputdir "$output_dir" --prerunmodifier "$description_modifier:$description_catalog" \
	"${selection[@]}" "$@")
wait "$!"
case "${checked[0]:-}" in
bench) kfsw_lock_fixture ROBOT ;;
offline) ;;
*) echo "ERROR: cannot determine Robot fixture requirements" >&2; exit 1 ;;
esac
# The planner has already expanded ROBOT_OPTIONS and any argument files.
unset ROBOT_OPTIONS
set -- "${checked[@]:2}"
if [[ ${#ids[@]} -gt 0 ]]; then
	export KFSW_HIL_CASE_IDS="${checked[1]}"
	set -- "$@" --exclude NOTkfsw:selected
fi

if [[ -n "$shape" ]]; then
	echo "ROBOT: shape: $shape"
	echo "ROBOT: needs: $(kfsw_shape_needs "$shape")"
	# Validate and export one inventory. A failed discovery must stop Robot.
	devices="$("$KFSW_HIL_DIR/preflight.sh" --export "$shape")" || exit 1
	# Discard optional ports that preflight rejected, including aliases of the console.
	if [[ "$shape" == board-can || "$shape" == board-uart ]]; then
		unset KFSW_F746_DEBUG_SERIAL KFSW_FTDI_DEVICE
	fi
	while IFS='=' read -r variable value; do
		[[ -z "$variable" ]] && continue
		if [[ "$variable" == KFSW_STLINK_SERIAL || -z "${!variable:-}" ]]; then
			export "$variable=$value"
			echo "ROBOT: $variable=$value"
		fi
	done <<<"$devices"
fi

echo "ROBOT: output: $output_dir"
echo "ROBOT: debug UART: ${KFSW_DEBUG_SERIAL:-not set}"
echo "ROBOT: FTDI UART: ${KFSW_FTDI_DEVICE:-auto-discover}"

exec "$description_python" -m robot "$@" "$KFSW_HIL_DIR"
