#!/usr/bin/env bash
set -Eeuo pipefail

# Inspect a real NUCLEO sysbuild separately from the mocked CLI checks below.
if [[ "${1:-}" == --check-mcuboot ]]; then
 python3 - "$2" <<'PYBUILD'
from pathlib import Path
import subprocess
import sys

build = Path(sys.argv[1])

def config(path):
    return dict(line.split("=", 1) for line in path.read_text().splitlines()
                if line.startswith("CONFIG_") and "=" in line)

boot = build / "mcuboot/zephyr"
app = config(build / "app/zephyr/.config")
loader = config(boot / ".config")
for symbol in ("KFSW_MCUBOOT_HOOK", "BOOT_GO_HOOKS", "KFSW_BOOT_STORE",
               "BOOT_SWAP_USING_OFFSET", "BOOT_VALIDATE_SLOT0"):
    assert loader.get(f"CONFIG_{symbol}") == "y", symbol
assert loader["CONFIG_KFSW_BOOT_ATTEMPTS_MAX"] == app["CONFIG_KFSW_BOOT_ATTEMPTS_MAX"]
assert loader["CONFIG_KFSW_BOOT_ATTEMPTS_MAX"] in ("3", "5", "10")
size = (boot / "zephyr.bin").stat().st_size
assert size <= 0x10000, size
symbols = subprocess.check_output(["nm", str(boot / "zephyr.elf")], text=True)
assert " T boot_go_hook" in symbols, "hook must override the weak default"
assert " T kfsw_boot_choose" in symbols
print(f"MCUBOOT CHECK: PASS; {size}/65536 bytes, attempts max "
      f"{loader['CONFIG_KFSW_BOOT_ATTEMPTS_MAX']} in both images")
PYBUILD
 exit
fi

repo_dir="$(dirname "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")")"
work_dir="$(mktemp -d /tmp/kfsw-build-options.XXXXXX)"
trap 'rm -rf -- "$work_dir"' EXIT

# Exercise the real build/common scripts without touching workspace outputs.
mkdir -p "$work_dir/bin"
cat > "$work_dir/bin/west" <<'SH'
#!/usr/bin/env bash
printf '%s\0' "$@" > "$BUILD_OPTIONS_CAPTURE"
exit "${BUILD_OPTIONS_WEST_STATUS:-0}"
SH
chmod +x "$work_dir/bin/west"
export PATH="$work_dir/bin:$PATH"
export KFSW_VENV_DIR="$work_dir/no-venv"
export KFSW_OUTPUT_ROOT="$work_dir/output with spaces"
export BUILD_OPTIONS_CAPTURE="$work_dir/args"
unset KFSW_EXTRA_CONF_FILE KFSW_MCUBOOT_KEY KFSW_BUILD_DIR KFSW_CMAKE_ARGS
unset KFSW_SYSBUILD KFSW_CONF_FILE KFSW_EXTRA_DTC_OVERLAY_FILE
unset KFSW_MCUBOOT_DTC_OVERLAY_FILE KFSW_CSP_VERSION
export KFSW_PRISTINE=auto

run_build() {
	rm -f "$BUILD_OPTIONS_CAPTURE"
	bash "$repo_dir/tools/build.sh" "$@" > "$work_dir/log" 2>&1
}

check_args() {
	python3 - "$BUILD_OPTIONS_CAPTURE" "$repo_dir" "$KFSW_OUTPUT_ROOT" "$@" <<'PY'
from pathlib import Path
import sys
capture, repo, output, target, board, *profile = sys.argv[1:]
actual = Path(capture).read_bytes().split(b'\0')[:-1]
expected = ['build', '-p', 'auto', '-b', board, f'{repo}/app',
            '-d', f'{output}/{target}', '--no-sysbuild']
if profile:
    expected += ['--extra-conf', profile[0]]
expected += ['--', f'-DUSER_CACHE_DIR={output}/cache']
assert actual == [value.encode() for value in expected], (actual, expected)
PY
}

run_build
check_args nucleo_l496zg nucleo_l496zg
run_build nucleo_l496zg
check_args nucleo_l496zg nucleo_l496zg
run_build linux
check_args linux native_sim/native/64

# The pristine minimal build must stay in this run's output tree, even
# when the caller has selected a different profile directory.
KFSW_BUILD_DIR="$work_dir/saved profile" "$repo_dir/tests/build-linux-minimal.sh" > "$work_dir/log"
mapfile -d '' -t args < "$BUILD_OPTIONS_CAPTURE"
[[ "${args[2]}" == always ]]
[[ "${args[7]}" == "$KFSW_OUTPUT_ROOT/tests/linux-minimal" ]]
[[ "${args[-1]}" == "-DCONF_FILE=$repo_dir/app/prj.conf;$repo_dir/tests/config/linux-minimal.conf" ]]

profile="$repo_dir/config/profiles/log-semihost.conf"
run_build nucleo_l496zg --semihost
check_args nucleo_l496zg nucleo_l496zg "$profile"
run_build --semihost
check_args nucleo_l496zg nucleo_l496zg "$profile"
run_build --profile log-semihost
check_args nucleo_l496zg+log-semihost nucleo_l496zg "$profile"
export KFSW_EXTRA_CONF_FILE="$work_dir/first profile.conf;$work_dir/second.conf"
run_build nucleo_l496zg
check_args nucleo_l496zg nucleo_l496zg "$KFSW_EXTRA_CONF_FILE"
run_build --semihost nucleo_l496zg
check_args nucleo_l496zg nucleo_l496zg "$KFSW_EXTRA_CONF_FILE;$profile"
unset KFSW_EXTRA_CONF_FILE
for target in nucleo_f746zg frdm_k64f; do
	run_build "$target" --semihost
	board="$target"
	[[ "$target" != frdm_k64f ]] || board=frdm_k64f/mk64f12
	check_args "$target" "$board" "$profile"
done
run_build --list-targets
[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
for file in "$repo_dir"/config/targets/*.env; do
	name="${file##*/}"
	grep -Fxq "${name%.env}" "$work_dir/log"
done
grep -Fxq "$(<"$repo_dir/config/default-target")" "$work_dir/log"
run_build --list-profiles
[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
grep -q '^nucleo-can .*overlay' "$work_dir/log"
grep -q '^linux-temperature$' "$work_dir/log"
run_build linux --profile linux-temperature
check_args linux+linux-temperature native_sim/native/64 "$repo_dir/config/profiles/linux-temperature.conf"
run_build --profile nucleo-can nucleo_l496zg --profile csp-v1
mapfile -d '' -t args < "$BUILD_OPTIONS_CAPTURE"
[[ "${args[7]}" == "$KFSW_OUTPUT_ROOT/nucleo_l496zg+nucleo-can+csp-v1" ]]
[[ "${args[8]}" == --no-sysbuild ]]
[[ "${args[9]}" == --extra-conf ]]
[[ "${args[10]}" == "$repo_dir/config/profiles/nucleo-can.conf;$repo_dir/config/profiles/csp-v1.conf" ]]
[[ "${args[11]}" == --extra-dtc-overlay ]]
[[ "${args[12]}" == "$repo_dir/config/profiles/nucleo-can.overlay" ]]
run_build --help
[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
grep -q -- '--semihost' "$work_dir/log"

expect_error() {
	local expected_status="$1" message="$2" status=0
	shift 2
	run_build "$@" || status=$?
	[[ "$status" == "$expected_status" ]]
	[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
	grep -F -- "$message" "$work_dir/log" > /dev/null
}
for jobs in -1 1.5 auto; do
	KFSW_JOBS="$jobs" expect_error 2 'KFSW_JOBS must be' linux
done
KFSW_JOBS=0 run_build linux
check_args linux native_sim/native/64
expect_error 2 'unknown option' --bogus
expect_error 2 'unknown profile' linux --profile missing
expect_error 2 'profile name' linux --profile
expect_error 2 'profile name' linux --profile ../foo
expect_error 2 'duplicate profile' linux --profile csp-v1 --profile linux-temperature --profile csp-v1
expect_error 2 'duplicate' --profile log-semihost --semihost
expect_error 2 'duplicate' --semihost --profile log-semihost
expect_error 2 'must be used alone' linux --list-targets
expect_error 2 'must be used alone' linux --list-profiles
expect_error 2 'expected one target name' nucleo_l496zg linux
expect_error 2 'expected one target name' ''
expect_error 2 'expected one target name' ../linux
expect_error 2 'duplicate --semihost' --semihost --semihost
expect_error 2 '--help must be used alone' --help linux
expect_error 1 'unsupported K-FSW target' nonexistent
for target in linux rpi_pico_w; do
	expect_error 2 '--semihost is unsupported' "$target" --semihost
	expect_error 2 'unsupported' "$target" --profile log-semihost
done
KFSW_PRISTINE=invalid expect_error 1 'KFSW_PRISTINE must be' nucleo_l496zg
KFSW_SYSBUILD=0 run_build nucleo_l496zg
check_args nucleo_l496zg nucleo_l496zg
KFSW_SYSBUILD=typo expect_error 2 'KFSW_SYSBUILD must be 0 or 1' nucleo_l496zg
KFSW_SYSBUILD=1 expect_error 1 'KFSW_SYSBUILD needs KFSW_MCUBOOT_KEY' nucleo_l496zg
key="$work_dir/test key.pem"
touch "$key"
KFSW_SYSBUILD=1 KFSW_MCUBOOT_KEY="$key" run_build nucleo_l496zg
mapfile -d '' -t args < "$BUILD_OPTIONS_CAPTURE"
[[ "${args[8]}" == --sysbuild ]]
[[ "${args[-1]}" == "-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"$key\"" ]]
status=0
BUILD_OPTIONS_WEST_STATUS=7 run_build nucleo_l496zg --semihost || status=$?
[[ "$status" == 7 ]]

# Runners must use the requested image and its own flash, even when a
# default image exists elsewhere in the workspace.
for image in linux linux-csp1 tests/linux-node2 tests/linux-node2-csp1 custom; do
	dir="$KFSW_OUTPUT_ROOT/$image"
	mkdir -p "$dir/zephyr"
	cat > "$dir/zephyr/zephyr.exe" <<'SH'
#!/bin/sh
printf "%s\n" "$0" "$@"
SH
	chmod +x "$dir/zephyr/zephyr.exe"
done
rm -f "$BUILD_OPTIONS_CAPTURE"
"$repo_dir/tools/kfsw-linux" run > "$work_dir/log"
[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
grep -Fxq -- "-flash=$KFSW_OUTPUT_ROOT/linux/kfsw-storage.bin" "$work_dir/log"
for version in 1 2; do
	suffix=""
	[[ "$version" != 1 ]] || suffix="-csp1"
	for node in 1 2; do
		expected="$KFSW_OUTPUT_ROOT/linux$suffix"
		[[ "$node" != 2 ]] || expected="$KFSW_OUTPUT_ROOT/tests/linux-node2$suffix"
		KFSW_CSP_VERSION="$version" "$repo_dir/tools/run-linux.sh" --node "$node" > "$work_dir/log"
		grep -Fxq -- "$expected/zephyr/zephyr.exe" "$work_dir/log"
		grep -Fxq -- "-flash=$expected/kfsw-storage.bin" "$work_dir/log"
	done
	KFSW_CSP_VERSION="$version" "$repo_dir/tools/kfsw-linux" run > "$work_dir/log"
	grep -Fxq -- "$KFSW_OUTPUT_ROOT/linux$suffix/zephyr/zephyr.exe" "$work_dir/log"
	[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
done
for node in 1 2; do
	KFSW_BUILD_DIR="$KFSW_OUTPUT_ROOT/custom" KFSW_CSP_VERSION=1 \
		"$repo_dir/tools/run-linux.sh" --node "$node" -flash=own > "$work_dir/log"
	grep -Fxq -- "$KFSW_OUTPUT_ROOT/custom/zephyr/zephyr.exe" "$work_dir/log"
	[[ "$(grep -c '^-flash=' "$work_dir/log")" == 1 ]]
	status=0
	KFSW_CSP_VERSION=3 "$repo_dir/tools/run-linux.sh" --node "$node" > "$work_dir/log" 2>&1 || status=$?
	[[ "$status" == 1 ]]
	grep -Fq 'KFSW_CSP_VERSION must be' "$work_dir/log"
done
KFSW_BUILD_DIR="$KFSW_OUTPUT_ROOT/custom" KFSW_CSP_VERSION=1 "$repo_dir/tools/kfsw-linux" run > "$work_dir/log"
grep -Fxq -- "$KFSW_OUTPUT_ROOT/custom/zephyr/zephyr.exe" "$work_dir/log"
[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
missing="$KFSW_OUTPUT_ROOT/linux+linux-temperature"
status=0
KFSW_BUILD_DIR="$missing" "$repo_dir/tools/kfsw-linux" run > "$work_dir/log" 2>&1 || status=$?
[[ "$status" == 1 && ! -e "$BUILD_OPTIONS_CAPTURE" ]]
grep -Fq "$missing/zephyr/zephyr.exe" "$work_dir/log"
grep -Fq 'requested profile' "$work_dir/log"
# An implicit directory can still be built on demand.
status=0
KFSW_OUTPUT_ROOT="$work_dir/missing" BUILD_OPTIONS_WEST_STATUS=7 \
	"$repo_dir/tools/kfsw-linux" run > "$work_dir/log" 2>&1 || status=$?
[[ "$status" == 7 && -e "$BUILD_OPTIONS_CAPTURE" ]]
status=0
KFSW_OUTPUT_ROOT="$work_dir/missing" KFSW_CSP_VERSION=1 "$repo_dir/tools/run-linux.sh" --node 1 \
	> "$work_dir/log" 2>&1 || status=$?
[[ "$status" == 1 ]]
grep -Fq 'linux-csp1/zephyr/zephyr.exe' "$work_dir/log"
grep -Fq 'KFSW_CSP_VERSION=1' "$work_dir/log"
grep -Fq 'tools/kfsw-linux build' "$work_dir/log"
KFSW_CSP_VERSION=1 "$repo_dir/tools/kfsw-linux" build > "$work_dir/log"
check_args linux-csp1 native_sim/native/64 "$repo_dir/config/profiles/csp-v1.conf"

# The quick start builds and runs a profile without reusing the default flash.
runner="$repo_dir/tools/kfsw-linux"
temperature="$repo_dir/config/profiles/linux-temperature.conf"
"$runner" build --profile linux-temperature > "$work_dir/log"
check_args linux+linux-temperature native_sim/native/64 "$temperature"
KFSW_CSP_VERSION=1 "$runner" build --profile linux-temperature > "$work_dir/log"
check_args linux-csp1+linux-temperature native_sim/native/64 "$repo_dir/config/profiles/csp-v1.conf;$temperature"
status=0
BUILD_OPTIONS_WEST_STATUS=7 "$runner" run --profile linux-temperature --profile log-shell > "$work_dir/log" 2>&1 || status=$?
[[ "$status" == 7 ]]
check_args linux+linux-temperature+log-shell native_sim/native/64 "$temperature;$repo_dir/config/profiles/log-shell.conf"
mkdir -p "$missing/zephyr"
cp "$KFSW_OUTPUT_ROOT/linux/zephyr/zephyr.exe" "$missing/zephyr/"
rm -f "$BUILD_OPTIONS_CAPTURE"
"$runner" run --profile linux-temperature -flash_in_ram > "$work_dir/log"
grep -Fxq -- "$missing/zephyr/zephyr.exe" "$work_dir/log"
grep -Fxq -- -flash_in_ram "$work_dir/log"
if grep -q '^-flash=' "$work_dir/log"; then exit 1; fi
"$runner" run --profile linux-temperature > "$work_dir/log"
grep -Fxq -- "-flash=$missing/kfsw-storage.bin" "$work_dir/log"
[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
reject_profile() {
	local status=0
	"$runner" "$@" > "$work_dir/log" 2>&1 || status=$?
	[[ "$status" == 2 && ! -e "$BUILD_OPTIONS_CAPTURE" ]]
	grep -q '^ERROR:' "$work_dir/log"
}
for action in build run; do
	reject_profile "$action" --profile
	reject_profile "$action" --profile ../linux-temperature
	reject_profile "$action" --profile no-such-example
	reject_profile "$action" --profile linux-temperature --profile linux-temperature
	reject_profile "$action" --profile log-semihost
	reject_profile "$action" --profile csp-v1
	KFSW_BUILD_DIR="$missing" reject_profile "$action" --profile linux-temperature
done
reject_profile build --typo
reject_profile run --profile=linux-temperature
reject_profile run -flash_in_ram --profile linux-temperature

# A normal build after a debug build must drop cached extras, even when
# west keeps the target directory under its default pristine policy.
mkdir -p "$KFSW_OUTPUT_ROOT/nucleo_l496zg"
printf 'EXTRA_CONF_FILE:UNINITIALIZED=%s\nEXTRA_DTC_OVERLAY_FILE:UNINITIALIZED=demo.overlay\n' \
	"$profile" > "$KFSW_OUTPUT_ROOT/nucleo_l496zg/CMakeCache.txt"
run_build nucleo_l496zg
mapfile -d '' -t args < "$BUILD_OPTIONS_CAPTURE"
[[ "${args[*]}" == *" -UEXTRA_CONF_FILE"* ]]
[[ "${args[*]}" == *" -UEXTRA_DTC_OVERLAY_FILE"* ]]
run_build nucleo_l496zg --semihost
mapfile -d '' -t args < "$BUILD_OPTIONS_CAPTURE"
[[ "${args[*]}" == *" --extra-conf $profile "* ]]
[[ "${args[*]}" != *" -UEXTRA_CONF_FILE"* ]]
[[ "${args[*]}" == *" -UEXTRA_DTC_OVERLAY_FILE"* ]]

# Reusing a ground role must not make its Kconfig input newer on every run.
# Otherwise each Robot pair regenerates CMake even when the role is unchanged.
export KGROUND_STATION_DIR="$work_dir/station"
export KGROUND_BUILD_ROOT="$KFSW_OUTPUT_ROOT/ground"
mkdir -p "$KGROUND_STATION_DIR/nodes"
cat > "$KGROUND_STATION_DIR/nodes/kfsw-ops.env" <<'SH'
KFSW_ROLE=kfsw-ops
KFSW_CSP_NODE=19
KFSW_LOCAL_LINK=16
KFSW_CSP_ROUTES="16 KISS"
SH
run_ground() {
	bash "$repo_dir/tools/k-ground" build kfsw-ops "$@" > "$work_dir/log" 2>&1
}
run_ground
ground_config="$KGROUND_BUILD_ROOT/config/kfsw-ops-node-19.conf"
cp "$ground_config" "$work_dir/ground.conf"
touch -d '2001-01-01 00:00:00 UTC' "$ground_config"
ground_stamp="$(stat -c %Y "$ground_config")"
run_ground
cmp "$ground_config" "$work_dir/ground.conf"
[[ "$(stat -c %Y "$ground_config")" == "$ground_stamp" ]]
sed -i 's/16 KISS/21 KISS/' "$KGROUND_STATION_DIR/nodes/kfsw-ops.env"
run_ground
grep -q '^CONFIG_KFSW_CSP_ROUTE_TABLE="21 KISS"$' "$ground_config"
[[ "$(stat -c %Y "$ground_config")" != "$ground_stamp" ]]
key="$work_dir/test key.pem"
touch "$key"
KFSW_SYSBUILD=1 KFSW_MCUBOOT_KEY="$key" run_build nucleo_l496zg
mapfile -d '' -t args < "$BUILD_OPTIONS_CAPTURE"
[[ "${args[8]}" == --sysbuild ]]
[[ "${args[-1]}" == "-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"$key\"" ]]
status=0
BUILD_OPTIONS_WEST_STATUS=7 run_ground || status=$?
[[ "$status" == 7 ]]

cp "$ground_config" "$work_dir/ground.conf"
grep -q 'CONFIG_KFSW_CSP_UART_PEER_ADDRESS' "$ground_config" && exit 1
rm -f "$BUILD_OPTIONS_CAPTURE"
status=0
run_ground --link 21 || status=$?
[[ "$status" == 1 ]]
[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
grep -Fq 'unknown argument: --link' "$work_dir/log"
cmp "$ground_config" "$work_dir/ground.conf"
rm -f "$BUILD_OPTIONS_CAPTURE"
run_ground --link-listen kiss
cmp "$ground_config" "$work_dir/ground.conf"
grep -q 'kiss' "$ground_config" && exit 1
rm -f "$BUILD_OPTIONS_CAPTURE"
status=0
run_ground --peer 21 || status=$?
[[ "$status" == 1 ]]
[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
grep -Fq 'unknown argument: --peer' "$work_dir/log"
sed -i 's/21 KISS/22 KISS/' "$KGROUND_STATION_DIR/nodes/kfsw-ops.env"
cp "$ground_config" "$work_dir/ground.conf"
for tool in cp mv; do
	cat > "$work_dir/bin/$tool" <<'SH'
#!/usr/bin/env bash
exit 91
SH
	chmod +x "$work_dir/bin/$tool"
	rm -f "$BUILD_OPTIONS_CAPTURE"
	status=0
	run_ground || status=$?
	[[ "$status" == 1 ]]
	[[ ! -e "$BUILD_OPTIONS_CAPTURE" ]]
	cmp "$ground_config" "$work_dir/ground.conf"
	if compgen -G "$ground_config.*" > /dev/null; then
		echo "ERROR: failed $tool left a temporary ground configuration" >&2
		exit 1
	fi
	rm "$work_dir/bin/$tool"
done
# Cargo can put host tools outside the checkout. Do not select binaries
# left by a previous build in the default target directory.
export CARGO_TARGET_DIR="$work_dir/rust output"
export KFSW_CSP_TOOLS_DIR="$work_dir/host-tools"
mkdir -p "$CARGO_TARGET_DIR/release" "$KFSW_CSP_TOOLS_DIR/target/release"
# The opt-in iperf suite starts its companion server from the same directory.
touch "$KFSW_CSP_TOOLS_DIR/Cargo.toml"
cat > "$work_dir/bin/cargo" <<'SH'
#!/usr/bin/env bash
printf '%s\0' "$@" > "$BUILD_OPTIONS_CAPTURE"
SH
chmod +x "$work_dir/bin/cargo"
"$repo_dir/tools/host-tools.sh" > "$work_dir/host-tools.log"
mapfile -d '' -t args < "$BUILD_OPTIONS_CAPTURE"
for tool in csp-kiss csp-iperf csp-ping-server; do
	[[ " ${args[*]} " == *" --bin $tool "* ]]
done

for tool in csp-kiss csp-iperf; do
	printf '%s\n' '#!/bin/sh' 'echo wrong-directory' > "$KFSW_CSP_TOOLS_DIR/target/release/$tool"
	cat > "$CARGO_TARGET_DIR/release/$tool" <<'SH'
#!/bin/sh
echo "${0##*/} $*"
SH
	chmod +x "$CARGO_TARGET_DIR/release/$tool" "$KFSW_CSP_TOOLS_DIR/target/release/$tool"
done
[[ "$("$repo_dir/tools/kfsw-linux" csp --help)" == "csp-kiss --help" ]]
[[ "$("$repo_dir/tools/kfsw-linux" csp perf --help)" == "csp-iperf --help" ]]

echo 'BUILD OPTIONS RESULT: PASS'
