#!/usr/bin/env bash
# Line, function and branch coverage of the unit suites, reported by gcovr
# through Twister. Integration and hardware tests are not included.
set -Eeuo pipefail

KFSW_COVERAGE_TOOL="$(readlink -f "${BASH_SOURCE[0]}")"
KFSW_CI_DIR="$(dirname "$KFSW_COVERAGE_TOOL")"
KFSW_TOOLS_DIR="$(dirname "$KFSW_CI_DIR")"
KFSW_REPO_DIR="$(dirname "$KFSW_TOOLS_DIR")"

source "$KFSW_TOOLS_DIR/_common.sh" linux

command -v gcovr >/dev/null || {
	echo "ERROR: gcovr is required"
	echo "  ./.venv/bin/pip install gcovr"
	exit 1
}

out_dir="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/coverage"
twister_out_dir="$out_dir/twister"
html_dir="$out_dir/html"

rm -rf "$out_dir"
mkdir -p "$out_dir"

# native_sim uses the host compiler, so use the host gcov. Twister fails when
# ZEPHYR_TOOLCHAIN_VARIANT is unset.
gcov_tool="${KFSW_GCOV_TOOL:-$(command -v gcov)}"
[[ -x "$gcov_tool" ]] || {
	echo "ERROR: no gcov found; set KFSW_GCOV_TOOL"
	exit 1
}

# gcovr reads gcovr.cfg from --coverage-basedir; without it the report covers
# all of Zephyr.
install -m 644 "$KFSW_REPO_DIR/config/gcovr.cfg" "$KFSW_ROOT/gcovr.cfg"

# CI shares compiled objects between build folders, which makes the source paths
# in them relative. gcov then finds no source and gcovr drops the whole report.
unset CCACHE_BASEDIR CCACHE_NOHASHDIR

# Twister only reports gcovr's exit code. Keep the end of its verbose log
# even if the failure has no standard error prefix, and bound it by bytes.
coverage_diagnostics()
{
	local status=$? log="$twister_out_dir/coverage.log"
	if [[ "$status" == 0 ]]; then
		return
	fi
	{
		gcovr --version
		"$gcov_tool" --version
		if [[ -f "$log" ]]; then
			tail -c 65536 "$log"
		fi
	} >"$out_dir/gcovr-diagnostics.log" 2>&1 || true
	if [[ -f "$log" ]]; then
		echo "COVERAGE: what gcovr said"
		grep -aE -A 20 '^\((ERROR|CRITICAL)\)|^Traceback' "$log" |
			tail -n 60 | tail -c 8192 || true
	fi
	echo "COVERAGE: see $out_dir/twister.log and $out_dir/gcovr-diagnostics.log"
}
trap coverage_diagnostics EXIT

echo "COVERAGE: running the unit suites instrumented, gcov $gcov_tool"
KFSW_TWISTER_OUT_DIR="$twister_out_dir" \
	ZEPHYR_TOOLCHAIN_VARIANT="${ZEPHYR_TOOLCHAIN_VARIANT:-zephyr}" \
	"$KFSW_CI_DIR/unit.sh" \
	--coverage \
	--coverage-basedir "$KFSW_ROOT" \
	--coverage-tool gcovr \
	--coverage-formats html,xml,txt \
	--gcov-tool "$gcov_tool" \
	>"$out_dir/twister.log" 2>&1 || {
	tail -c 4096 "$out_dir/twister.log" || true
	echo "COVERAGE RESULT: FAIL"
	exit 1
}

for report in coverage.json coverage_summary.json coverage/{index.html,coverage.xml,coverage.txt}; do
	if [[ ! -s "$twister_out_dir/$report" ]]; then
		echo "COVERAGE RESULT: FAIL - missing or empty $report"
		exit 1
	fi
done

# gcovr can exit successfully with no coverage data; check the totals.
summary="$twister_out_dir/coverage_summary.json"
measured="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["line_total"])' \
	"$summary" 2>/dev/null || echo 0)"
if [[ "$measured" -eq 0 ]]; then
	echo "COVERAGE RESULT: FAIL - nothing was measured; see $out_dir/twister.log"
	exit 1
fi

python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
for key, label in (("line", "lines"), ("function", "functions"), ("branch", "branches")):
    print("%-10s %5.1f%%  %6d / %d" % (
        label, d[key + "_percent"], d[key + "_covered"], d[key + "_total"]))
' "$summary"

# Recovery and boot code may not lose coverage. The floors are what the suites
# reach today; the target is in the same file. gcovr's own thresholds only
# colour the report, so the gate is here. Percentages are computed from the
# detailed report, which is the one Twister writes.
python3 - "$twister_out_dir/coverage.json" "$KFSW_REPO_DIR/config/coverage-floors.json" <<'PYGATE'
import json, sys

report, floors_path = sys.argv[1], sys.argv[2]
floors = json.load(open(floors_path))


def percentages(entry):
    """What gcovr reports, which is not what the raw line list says: lines and
    branches it marked gcovr/excluded are left out of its own percentages, so
    counting them here would read an exclusion as a regression."""
    lines = [line for line in entry["lines"] if not line.get("gcovr/excluded")]
    covered = sum(1 for line in lines if line["count"] > 0)
    branches = [branch for line in lines for branch in line["branches"]
                if not branch.get("gcovr/excluded")]
    taken = sum(1 for branch in branches if branch["count"] > 0)
    return (100.0 * covered / len(lines) if lines else 0.0,
            100.0 * taken / len(branches) if branches else 0.0)


# Validate the full unit run independently of gcovr's collection filters.
# A missing filter can drop a whole repository without affecting boot floors.
covered_files = []
measured = {}
for entry in json.load(open(report))["files"]:
    if any(line["count"] > 0 and not line.get("gcovr/excluded") for line in entry["lines"]):
        covered_files.append(entry["file"])
    for name in floors["files"]:
        if entry["file"].endswith(name):
            measured[name] = percentages(entry)

failures = []
for prefix in floors["required_prefixes"]:
    if not any(path.startswith(prefix) for path in covered_files):
        failures.append(f"{prefix}: no covered lines")

for name, limit in sorted(floors["files"].items()):
    if name not in measured:
        failures.append(f"{name}: not in the coverage report")
        continue
    line_percent, branch_percent = measured[name]
    print("COVERAGE FLOOR: %-44s lines %5.1f%% (>=%d)  branches %5.1f%% (>=%d)"
          % (name, line_percent, limit["lines"], branch_percent, limit["branches"]))
    for value, label in ((line_percent, "lines"), (branch_percent, "branches")):
        if value + 0.05 < limit[label]:
            failures.append(f"{name}: {label} {value:.1f}% below the {limit[label]}% floor")

if failures:
    print("COVERAGE RESULT: FAIL - incomplete report or coverage below the floor")
    for line in failures:
        print(f"  {line}")
    raise SystemExit(1)
print(f"COVERAGE FLOORS: PASS (target {floors['target']}%)")
PYGATE

mv "$twister_out_dir/coverage" "$html_dir"
echo
echo "COVERAGE: $html_dir/index.html"
echo "COVERAGE: serve it with $KFSW_REPO_DIR/tools/coverage/serve.sh"
echo "COVERAGE RESULT: PASS"
