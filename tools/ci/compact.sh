#!/usr/bin/env bash
set -Eeuo pipefail

mode="${1-unit}"
if (( $# > 1 )) || [[ ! "$mode" =~ ^(unit|ubsan|asan)$ ]]; then
	echo "Usage: $0 [unit|ubsan|asan]" >&2
	exit 2
fi

ci="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"
source "$ci/../_common.sh" linux

out="$(mktemp -d "${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/compact-$mode.XXXXXX")"
export KFSW_OUTPUT_ROOT="$out"
export KFSW_BUILD_DIR="$out/linux"
export KFSW_RESTART_RECEIPT="$out/restart.rev"
export KFSW_BOOT_BUDGET_RECEIPT="$out/boot-budget.rev"
echo "COMPACT: $out"

KFSW_TWISTER_OUT_DIR="$out/plan" "$ci/$mode.sh" --dry-run
if [[ ! -s "$out/plan/testplan.json" ]]; then
	echo "ERROR: missing Twister plan" >&2
	exit 1
fi

# The recovery guards recompile against generated headers and restart the binary.
KFSW_TWISTER_OUT_DIR="$out/recovery" "$ci/$mode.sh" -s kfsw.services.fwu.recovery
if [[ ! -s "$KFSW_RESTART_RECEIPT" ]]; then
	echo "ERROR: missing FWU restart receipt" >&2
	exit 1
fi
KFSW_TWISTER_OUT_DIR="$out/bulk" "$ci/$mode.sh" \
	--test-pattern '^(?!kfsw[.]services[.]fwu[.]recovery$).*' --runtime-artifact-cleanup=pass

"$KFSW_REPO_DIR/tests/boot-budget-smoke.sh"
python3 "$ci/unit-cases.py" --plan "$out/plan/testplan.json" \
	--boot-budget "$KFSW_BOOT_BUDGET_RECEIPT" --restart "$KFSW_RESTART_RECEIPT" \
	"$out/recovery/twister.json" "$out/bulk/twister.json"

# Keep binaries, configurations and logs for both hosted checks. Start at
# the private root so find never follows a link in either build path.
(
	[[ ! -L "$out" ]] || exit 1
	CDPATH='' cd -P -- "$out" || exit 1
	find -P . -xdev -type f \( \
		\( -path './recovery/*' -o -path './tests/boot-budget/*' \) \
			\( -name '*.o' -o -name '*.obj' -o -name '*.a' \) \
		-o -path './bulk/*/build.ninja' -o -path './bulk/*/CMakeFiles/rules.ninja' \
	\) -delete
)
echo "COMPACT RESULT: PASS ($out)"
