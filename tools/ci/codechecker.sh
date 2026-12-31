#!/usr/bin/env bash
# clang-tidy, driven by CodeChecker, over the NUCLEO image and the services
# only the Linux composition carries. A MEDIUM or worse report in K-FSW code
# fails the stage; LOW reports are listed. A reviewed false positive is marked
# in the source with a codechecker_false_positive comment and its reason.
#
#   ./.venv/bin/pip install -r k-fsw/tools/ci/analysis-requirements.txt
set -Eeuo pipefail

KFSW_CODECHECKER_TOOL="$(readlink -f "${BASH_SOURCE[0]}")"
KFSW_CI_DIR="$(dirname "$KFSW_CODECHECKER_TOOL")"
KFSW_TOOLS_DIR="$(dirname "$KFSW_CI_DIR")"

tests_only=false
if [[ $# == 2 && "$1" == --tests-only ]]; then
	tests_only=true
	twister_dir="$(readlink -f "$2")"
elif [[ $# != 0 ]]; then
	echo "Usage: codechecker.sh [--tests-only <twister-output>]" >&2
	exit 2
fi

source "$KFSW_TOOLS_DIR/_common.sh" nucleo_l496zg

command -v CodeChecker >/dev/null && command -v clang-tidy >/dev/null || {
	echo "ERROR: CodeChecker and clang-tidy are required"
	echo "  ./.venv/bin/pip install -r $KFSW_CI_DIR/analysis-requirements.txt"
	exit 1
}

out_dir="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/codechecker"
$tests_only && out_dir="${out_dir}-tests"
out_dir="$(readlink -m "$out_dir")"
if $tests_only && [[ "$twister_dir/" == "$out_dir/"* ]]; then
	echo "ERROR: Twister input must be outside $out_dir" >&2
	exit 1
fi
services_dir="$out_dir/services"
reports="$out_dir/reports"
rm -rf "$out_dir"
mkdir -p "$out_dir"

if ! $tests_only; then
	echo "CODECHECKER: building nucleo_l496zg"
	"$KFSW_TOOLS_DIR/build.sh" nucleo_l496zg >"$out_dir/build.log" 2>&1

	# Configured, and its generated headers made, but not built: it would not fit.
	echo "CODECHECKER: configuring the services the NUCLEO leaves out"
	cache_args=()
	if [[ -n "${KFSW_OUTPUT_ROOT:-}" ]]; then
		cache_args+=(-- "-DUSER_CACHE_DIR=$KFSW_OUTPUT_ROOT/cache")
	fi
	west build -p always -b "$ZEPHYR_BOARD" "$KFSW_REPO_DIR/app" -d "$services_dir" --cmake-only \
		--extra-conf "$KFSW_REPO_DIR/tests/config/sca-services.conf" \
		--extra-dtc-overlay "$KFSW_REPO_DIR/config/profiles/nucleo-mcuboot-flash.overlay" \
		--extra-dtc-overlay "$KFSW_REPO_DIR/config/profiles/nucleo-mcuboot-fwu.overlay" \
		"${cache_args[@]}" \
		>>"$out_dir/build.log" 2>&1
	cmake --build "$services_dir" --target syscall_list_h_target driver_validation_h_target \
		kobj_types_h_target offsets_h version_h >>"$out_dir/build.log" 2>&1
	merge_args=(--databases "$KFSW_BUILD_DIR/compile_commands.json" "$services_dir/compile_commands.json")
else
	merge_args=(--tests-only "$KFSW_REPO_DIR" "$twister_dir")
fi

units="$(python3 "$KFSW_CI_DIR/codechecker-merge.py" "$out_dir/compile_commands.json" "${merge_args[@]}")"
if [[ ! -s "$out_dir/compile_commands.json" || "${units:-0}" -lt 1 ]]; then
	echo "CODECHECKER RESULT: FAIL (no translation units to analyse)"
	exit 1
fi
echo "CODECHECKER: $units translation units"

python3 - "$KFSW_REPO_DIR" "$KFSW_ROOT" >"$out_dir/skip.txt" <<'SKIP'
import glob
from pathlib import Path
import sys

repo, workspace = map(Path, sys.argv[1:])
roots = [repo / "app", repo / "tests"] + [workspace / name for name in (
    "kfsw-platform", "kfsw-services", "kfsw-comms", "kfsw-modules")]
print("-*/third_party/*")
for root in roots:
    print("+" + glob.escape(str(root.resolve())) + "/*")
print("-*")
SKIP

# Two checkers are off: include cycles are in Zephyr's own headers, and a
# const k_tid_t is how Zephyr declares a thread.
echo "CODECHECKER: analysing"
# The analyser's own exit status decides whether it ran. Swallowing it meant a
# crashed analyser and a clean report were the same thing, and the stage passed.
checker_args=(--disable misc-header-include-cycle --disable misc-misplaced-const)
if $tests_only; then
	# CodeChecker omits clang-analyzer-* from its checker list; Checks passes the profile to clang-tidy.
	cat >"$out_dir/tidyargs.txt" <<'TIDY'
-config='{"Checks":"-*,bugprone-sizeof-expression,bugprone-suspicious-memset-usage,bugprone-misplaced-widening-cast,clang-analyzer-core.*","HeaderFilterRegex":".*"}'
TIDY
	checker_args=(--analyzer-config "clang-tidy:cc-verbatim-args-file=$out_dir/tidyargs.txt")
fi
analysis_jobs="${KFSW_JOBS:-0}"
[[ "$analysis_jobs" != 0 ]] || analysis_jobs="$(nproc)"
analyze_status=0
# Picolibc builds use -nostdinc and need GCC's intrinsic headers for clang analysis.
CodeChecker analyze "$out_dir/compile_commands.json" --analyzers clang-tidy \
	--keep-gcc-intrin --compile-uniqueing none \
	--skip "$out_dir/skip.txt" "${checker_args[@]}" \
	-j "$analysis_jobs" -o "$reports" \
	>"$out_dir/analyze.log" 2>&1 || analyze_status=$?
analysed="$(sed -n 's/.*Total analyzed compilation commands: \([0-9]\+\).*/\1/p' \
	"$out_dir/analyze.log" | tail -1)"
failed="$(grep -acE '^\[ERROR[^]]*\] - Analyzing .* failed!' "$out_dir/analyze.log" || true)"
skipped="$(sed -n 's/.*Skipped compilation commands: \([0-9]\+\).*/\1/p' \
	"$out_dir/analyze.log" | tail -1)"
echo "CODECHECKER: ${analysed:-0} of $units units analysed, ${skipped:-0} skipped," \
	"$failed failed"
if [[ "$analyze_status" -ne 0 ]]; then
	echo "CODECHECKER RESULT: FAIL (the analyser exited $analyze_status)"
	tail -20 "$out_dir/analyze.log"
	exit 1
fi
if [[ ! "$analysed" =~ ^[0-9]+$ || "$analysed" -lt 1 || "$failed" -gt 0 ]]; then
	echo "CODECHECKER RESULT: FAIL (nothing analysed, or a unit failed)"
	tail -20 "$out_dir/analyze.log"
	exit 1
fi

if $tests_only && [[ "$analysed" -ne "$units" || "${skipped:-0}" != 0 ]]; then
	echo "CODECHECKER RESULT: FAIL (incomplete test analysis)"
	tail -20 "$out_dir/analyze.log"
	exit 1
fi

# parse exits 2 when it has findings to show, which is not a failure. Anything
# else is, and reading a report it could not produce is how a gate lies.
parse_status=0
CodeChecker parse "$reports" --export html -o "$out_dir/html" >/dev/null 2>&1 || parse_status=$?
if [[ "$parse_status" -ne 0 && "$parse_status" -ne 2 ]]; then
	echo "CODECHECKER RESULT: FAIL (the HTML export exited $parse_status)"
	exit 1
fi
parse_status=0
CodeChecker parse "$reports" >"$out_dir/reports.txt" 2>&1 || parse_status=$?
if [[ "$parse_status" -ne 0 && "$parse_status" -ne 2 ]]; then
	echo "CODECHECKER RESULT: FAIL (parsing the reports exited $parse_status)"
	tail -20 "$out_dir/reports.txt"
	exit 1
fi
if [[ ! -f "$out_dir/reports.txt" ]]; then
	echo "CODECHECKER RESULT: FAIL (no report to read)"
	exit 1
fi

finding_status=0
python3 - "$KFSW_REPO_DIR" "$KFSW_ROOT" "$out_dir/reports.txt" "$tests_only" <<'REPORTS' || finding_status=$?
from pathlib import Path
import re
import sys

repo, workspace, report, tests_only = sys.argv[1:]
repo = Path(repo).resolve()
roots = [repo] + [(Path(workspace) / name).resolve() for name in (
    "kfsw-platform", "kfsw-services", "kfsw-comms", "kfsw-modules")]
failures = 0
for line in sorted(set(Path(report).read_text().splitlines())):
    match = re.match(r"^\[([A-Z]+)\] (.*?):[0-9]+", line)
    if not match:
        continue
    severity, filename = match.groups()
    source = Path(filename).resolve()
    if not any(source.is_relative_to(root) for root in roots):
        continue
    if "third_party" in source.parts:
        continue
    print(line)
    curated_test = (tests_only == "true" and source.is_relative_to(repo / "tests"))
    if curated_test or severity in ("MEDIUM", "HIGH", "CRITICAL"):
        failures += 1
if failures:
    print(f"CODECHECKER RESULT: FAIL ({failures} gated findings in K-FSW code)")
    sys.exit(1)
REPORTS
echo "CODECHECKER: report in $out_dir/html/index.html"
[[ "$finding_status" == 0 ]] || exit 1
echo "CODECHECKER RESULT: PASS"
