#!/usr/bin/env bash
set -Eeuo pipefail

KFSW_ROBOT_RUNNER="$(readlink -f "${BASH_SOURCE[0]}")"
KFSW_HIL_DIR="$(dirname "$KFSW_ROBOT_RUNNER")"
KFSW_TESTS_DIR="$(dirname "$KFSW_HIL_DIR")"
KFSW_REPO_DIR="$(dirname "$KFSW_TESTS_DIR")"
KFSW_WORKSPACE_ROOT="$(dirname "$KFSW_REPO_DIR")"
KFSW_TERMINAL_RUNNER="$KFSW_TESTS_DIR/platform/robot-terminal-runner"

if [[ ! -f "$KFSW_TERMINAL_RUNNER/src/tmux_interaction_lib.py" ]]; then
	echo "ERROR: robot-terminal-runner submodule is not initialized"
	echo "Run: git -C $KFSW_REPO_DIR submodule update --init --recursive"
	exit 1
fi

export KFSW_REPO_DIR
export PYTHONPATH="$KFSW_TERMINAL_RUNNER/src${PYTHONPATH:+:$PYTHONPATH}"

output_dir="${KFSW_ROBOT_OUT_DIR:-${KFSW_OUTPUT_ROOT:-$KFSW_WORKSPACE_ROOT/build}/robot}"

# A scenario that writes a directory of results refuses an existing one, so
# that two runs cannot be read as one. That turns the second run on a desk
# into a failure whose message is about a directory and not about the bench,
# which is a slow thing to recognise. The runner owns the output tree, so it
# clears those directories here rather than asking each case to tolerate
# leftovers. tools/ci/robot.sh does the same for the suites it drives.
rm -rf -- "${output_dir:?}/iperf-bench"

# shellcheck source=tests/hil/shapes.sh
source "$KFSW_HIL_DIR/shapes.sh"

selection=()

# A bare name is a bench shape. Anything starting with a dash is passed to
# Robot as before, which is what CI and the documented one-off runs do.
if [[ $# -gt 0 && "$1" != -* ]]; then
	shape="$1"
	shift
	if ! kfsw_shape_needs "$shape" >/dev/null; then
		echo "ERROR: $shape is not a bench shape" >&2
		echo "Known: ${KFSW_SHAPES[*]}" >&2
		exit 2
	fi
	read -r -a selection <<<"$(kfsw_shape_selection "$shape")"
	echo "ROBOT: shape: $shape"
	echo "ROBOT: needs: $(kfsw_shape_needs "$shape")"
	if [[ -x "$KFSW_HIL_DIR/preflight.sh" ]]; then
		"$KFSW_HIL_DIR/preflight.sh" "$shape" || exit 1
		# Point the fixtures at the devices that were found. A bench with two
		# boards on it has more than one /dev/ttyACM, and the lower number is
		# not the one under test.
		while IFS='=' read -r variable value; do
			[[ -z "$variable" ]] && continue
			if [[ -z "${!variable:-}" ]]; then
				export "$variable=$value"
				echo "ROBOT: $variable=$value"
			fi
		done < <("$KFSW_HIL_DIR/preflight.sh" --export)
	fi
	if [[ "$shape" == board || "$shape" == board-can ]]; then
		# A board that is not running a flight image has no snapshot to delete
		# through its console, and the first case flashes it.
		"$KFSW_HIL_DIR/resources/clear-parameters.sh" ||
			echo "ROBOT: the saved parameters were not cleared"
	fi
elif [[ $# -eq 0 ]]; then
	# Running every suite on a desk that cannot serve them wastes bench time,
	# so say what this one can do instead of trying everything.
	echo "Give a bench shape, or Robot options to pass through."
	echo
	for shape in "${KFSW_SHAPES[@]}"; do
		printf '  %-12s %s\n' "$shape" "$(kfsw_shape_needs "$shape")"
	done
	echo
	echo "What this bench can run right now:"
	echo
	exec "$KFSW_HIL_DIR/preflight.sh"
fi

description_python="$KFSW_WORKSPACE_ROOT/.venv/bin/python"
[[ -x "$description_python" ]] || description_python=python3
if ! "$description_python" -c 'import robot, yaml' >/dev/null 2>&1; then
	echo "ERROR: Robot Framework is required (with PyYAML in $description_python)" >&2
	echo "Install: $description_python -m pip install -r $KFSW_HIL_DIR/requirements.txt" >&2
	exit 1
fi
description_modifier="$KFSW_REPO_DIR/tools/hil/test_descriptions.py"
description_catalog="$KFSW_HIL_DIR/catalog.yaml"
"$description_python" "$description_modifier" check "$description_catalog" \
    "$KFSW_HIL_DIR" --repo-root "$KFSW_REPO_DIR"

echo "ROBOT: output: $output_dir"
echo "ROBOT: debug UART: ${KFSW_DEBUG_SERIAL:-not set}"
echo "ROBOT: FTDI UART: ${KFSW_FTDI_DEVICE:-auto-discover}"

exec "$description_python" -m robot --outputdir "$output_dir" \
	--prerunmodifier "$description_modifier:$description_catalog" \
	${selection[@]+"${selection[@]}"} "$@" "$KFSW_HIL_DIR"
