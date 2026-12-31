#!/usr/bin/env bash
set -Eeuo pipefail

KFSW_UNIT_TOOL="$(readlink -f "${BASH_SOURCE[0]}")"
KFSW_CI_DIR="$(dirname "$KFSW_UNIT_TOOL")"
KFSW_TOOLS_DIR="$(dirname "$KFSW_CI_DIR")"
KFSW_REPO_DIR="$(dirname "$KFSW_TOOLS_DIR")"

source "$KFSW_TOOLS_DIR/_common.sh" linux

mode=twister

# Twister appends each -p. Supply defaults only when the caller chose none.
platforms=(--platform native_sim/native/64 --platform native_sim/native)
run_tests=true
update_report=true
report_dir=
report_name=twister
report_suffix=
next_field=
for arg in "$@"; do
	if [[ -n "$next_field" ]]; then
		printf -v "$next_field" '%s' "$arg"
		next_field=
		continue
	fi
	# Twister accepts clusters such as -vy. Peel only switches that take
	# no value. In -vsmytest, everything after s is the suite name.
	while [[ "$arg" =~ ^-[fGKbcCmDilNknSuvWyh]. ]]; do
		case "$arg" in
			-[byh]*) run_tests=false ;;
			-u*) update_report=false ;;
		esac
		arg="-${arg:2}"
	done
	case "$arg" in
		--enable-asan|--enable-lsan)
			mode=asan
			;;
		--enable-ubsan)
			mode=ubsan
			;;
		-p*|--platform|--platform=*) platforms=() ;;
		-y|--dry-run|-b|--build-only|--prep-artifacts-for-testing|--cmake-only|\
		--list-tests|--list-tags|--test-tree|-E*|--save-tests|--save-tests=*|\
		-z*|--size|--size=*|--generate-hardware-map|--generate-hardware-map=*|\
		--report-summary|--report-summary=*|-h|--help) run_tests=false ;;
		-u|--no-update) update_report=false ;;
		-o|--report-dir) next_field=report_dir ;;
		-o*) report_dir="${arg#-o}"; report_dir="${report_dir#=}" ;;
		--report-dir=*) report_dir="${arg#*=}" ;;
		--report-name) next_field=report_name ;;
		--report-name=*) report_name="${arg#*=}" ;;
		--report-suffix) next_field=report_suffix ;;
		--report-suffix=*) report_suffix="${arg#*=}" ;;
		-O*|--outdir|--outdir=*)
			echo "Use KFSW_TWISTER_OUT_DIR so the checks read the same output as Twister" >&2
			exit 2
			;;
	esac
done

twister_out_dir="${KFSW_TWISTER_OUT_DIR:-${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/$mode}"
cache_args=()
if [[ -n "${KFSW_OUTPUT_ROOT:-}" ]]; then
	cache_args+=("--extra-args=USER_CACHE_DIR=$KFSW_OUTPUT_ROOT/cache")
fi

echo "UNIT: Twister output: $twister_out_dir"
# Twister runs this many builds at once and each one compiles in parallel, so
# the two multiply: --jobs 8 with eight-way builds measured a peak of 36
# compilers and a load of 28 on a 16-core machine. Give Twister the job count
# and build each instance serially, which keeps the peak at the job count.
twister_jobs=()
if [[ "${KFSW_JOBS:-0}" != "0" ]]; then
	twister_jobs=(--jobs "$KFSW_JOBS")
	export CMAKE_BUILD_PARALLEL_LEVEL=1
fi

# Twister can return success when platform filters remove every suite.
# A previous report may still exist with --no-clean or --report-dir.
report="${report_dir:-$twister_out_dir}/${report_name:-twister}${report_suffix:+_$report_suffix}.json"
before="$(stat -c '%i %y' -- "$report" 2>/dev/null || true)"
status=0
west twister \
	"${twister_jobs[@]}" \
	--inline-logs \
	--outdir "$twister_out_dir" \
	"${platforms[@]}" \
	--testsuite-root "$KFSW_REPO_DIR/tests/unit" \
	--testsuite-root "$KFSW_ROOT/kfsw-modules/tests" \
	"${cache_args[@]}" "$@" || status=$?

if ! "$run_tests"; then
	echo "UNIT: tests not executed ($twister_out_dir)"
	exit "$status"
fi

# A sanitizer can report an error and let the test finish successfully.
if [[ "$mode" != twister && -d "$twister_out_dir" ]]; then
	reports='ERROR: (AddressSanitizer|LeakSanitizer):|runtime error:'
	# Twister captures stdout and stderr in separate logs. Skip generated
	# CMake trees and avoid opening every build artifact in each suite.
	matches="$(grep -rhIE --include='*.log' --exclude-dir=CMakeFiles \
		-- "$reports" "$twister_out_dir" || [[ $? == 1 ]])"
	if [[ -n "$matches" ]]; then
		printf '%s\n' "$matches" | sort -u
		echo "${mode^^} RESULT: FAIL"
		exit 1
	fi
fi
if [[ "$status" != 0 ]]; then
	echo "UNIT RESULT: FAIL ($twister_out_dir)"
	exit "$status"
fi

if ! "$update_report"; then
	echo "UNIT: --no-update disabled result verification"
	exit 0
fi
if [[ "$(stat -c '%i %y' -- "$report" 2>/dev/null || true)" == "$before" ]]; then
	echo "ERROR: Twister produced no fresh report: $report" >&2
	exit 1
fi
python3 "$KFSW_CI_DIR/unit-parts.py" passed "$report"

# A split run leaves an empty directory for each suite that another part builds,
# so look for the build itself.
recovery_config="$(find "$twister_out_dir" -type f \
	-path '*/kfsw.services.fwu.recovery/zephyr/.config' -print -quit)"
if [[ -n "$recovery_config" ]]; then
	recovery_build="${recovery_config%/zephyr/.config}"
	echo "UNIT: FWU recovery guards and restart"
	started=$SECONDS
	python3 "$KFSW_REPO_DIR/tests/unit/services_fwu/check_recovery.py" "$recovery_build"
	if [[ -n "${KFSW_RESTART_RECEIPT:-}" ]]; then
		mkdir -p "$(dirname "$KFSW_RESTART_RECEIPT")"
		(set -C; git -C "$KFSW_REPO_DIR" rev-parse HEAD >"$KFSW_RESTART_RECEIPT")
	fi
	echo "UNIT: FWU recovery guards and restart added $((SECONDS - started))s"
elif [[ $# -eq 0 ]]; then
	echo "ERROR: Twister did not produce the FWU recovery build" >&2
	exit 1
else
	echo "UNIT: FWU recovery guards and restart NOT RUN: selection has no recovery build"
fi

if [[ "$mode" == twister ]]; then
	echo "UNIT RESULT: PASS ($twister_out_dir)"
else
	echo "${mode^^} RESULT: PASS"
fi
