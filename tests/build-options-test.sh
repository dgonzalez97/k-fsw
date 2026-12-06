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
unset KFSW_MCUBOOT_DTC_OVERLAY_FILE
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
            '-d', f'{output}/{target}']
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
profile="$repo_dir/config/profiles/log-semihost.conf"
run_build nucleo_l496zg --semihost
check_args nucleo_l496zg nucleo_l496zg "$profile"
run_build --semihost
check_args nucleo_l496zg nucleo_l496zg "$profile"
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
expect_error 2 'unknown option' --bogus
expect_error 2 'expected one target name' nucleo_l496zg linux
expect_error 2 'expected one target name' ''
expect_error 2 'expected one target name' ../linux
expect_error 2 'duplicate --semihost' --semihost --semihost
expect_error 2 '--help must be used alone' --help linux
expect_error 1 'unsupported K-FSW target' nonexistent
for target in linux rpi_pico_w; do
	expect_error 2 '--semihost is unsupported' "$target" --semihost
done
KFSW_PRISTINE=invalid expect_error 1 'KFSW_PRISTINE must be' nucleo_l496zg
KFSW_SYSBUILD=1 expect_error 1 'KFSW_SYSBUILD needs KFSW_MCUBOOT_KEY' nucleo_l496zg
status=0
BUILD_OPTIONS_WEST_STATUS=7 run_build nucleo_l496zg --semihost || status=$?
[[ "$status" == 7 ]]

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
status=0
BUILD_OPTIONS_WEST_STATUS=7 run_ground || status=$?
[[ "$status" == 7 ]]

cp "$ground_config" "$work_dir/ground.conf"
! grep -q 'CONFIG_KFSW_CSP_UART_PEER_ADDRESS' "$ground_config"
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
! grep -q 'kiss' "$ground_config"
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
echo 'BUILD OPTIONS RESULT: PASS'
