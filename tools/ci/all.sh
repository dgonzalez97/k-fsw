#!/usr/bin/env bash
set -Eeuo pipefail

ci="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"
repo="$(dirname "$(dirname "$ci")")"
software=(workspace build metrics icd golden quality unit coverage integration csp-v1 valgrind robot docs)

usage() {
	echo "Usage: $0 [--plan] [--suite software|board | --stage NAME ...]"
	echo "Software stages: ${software[*]}"
	echo "The board suite runs all software stages before physical checks."
}

suite=
preview=false
requested=()
while (( $# )); do
	case "$1" in
		--help) usage; exit 0 ;;
		--plan) preview=true ;;
		--suite)
			if [[ -n "$suite" || ( "${2:-}" != software && "${2:-}" != board ) ]]; then
				usage >&2
				exit 2
			fi
			suite="$2"
			shift
			;;
		--stage)
			if [[ ! "${2:-}" =~ ^[a-z0-9-]+$ || " ${software[*]} " != *" $2 "* ]]; then
				usage >&2
				exit 2
			fi
			requested+=("$2")
			shift
			;;
		*) usage >&2; exit 2 ;;
	esac
	shift
done

# Select in suite order. A stage name can never opt into device access.
stages=()
if (( ${#requested[@]} )); then
	[[ -z "$suite" ]] || { usage >&2; exit 2; }
	for stage in "${software[@]}"; do
		if [[ " ${requested[*]} " == *" $stage "* ]]; then
			stages+=("$stage")
		fi
	done
else
	stages=("${software[@]}")
	if [[ "$suite" == board ]]; then stages+=(board); fi
fi
if $preview; then
	printf '%s\n' "${stages[@]}"
	exit 0
fi

cd "$(dirname "$repo")"
if [[ -f .venv/bin/activate ]]; then source .venv/bin/activate; fi
# Each stage chooses its target. A shared KFSW_BUILD_DIR would mix images.
unset KFSW_BUILD_DIR

total=${#stages[@]}
done_count=0
trap 'echo "CI stopped at $stage ($done_count/$total complete)" >&2' ERR
for stage in "${stages[@]}"; do
	echo "CI $((done_count + 1))/$total: $stage"
	case "$stage" in
		workspace)
			"$repo/tools/zephyr-patch.sh" --check
			"$repo/tests/zephyr-patch.sh"
			west manifest --validate
			;;
		icd) "$repo/tools/docs/icd-source.py" --check ;;
		golden) python3 "$ci/golden.py" ;;
		*) "$ci/$stage.sh" ;;
	esac
	done_count=$((done_count + 1))
done
echo "CI completed $done_count/$total stages"
