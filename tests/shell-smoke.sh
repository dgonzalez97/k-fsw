#!/usr/bin/env bash
set -Eeuo pipefail

# shellcheck source=tests/csp-version.sh
source "$(dirname "$0")/csp-version.sh"
build_dir_override="${KFSW_BUILD_DIR:-}"
source "$(dirname "$0")/../tools/_common.sh" linux

if [[ -z "$build_dir_override" && -n "$csp_suffix" ]]; then
    KFSW_BUILD_DIR="${KFSW_OUTPUT_ROOT:-$KFSW_ROOT/build}/linux$csp_suffix"
fi

executable="$KFSW_BUILD_DIR/zephyr/zephyr.exe"
work_dir="$(mktemp -d "${TMPDIR:-/tmp}/kfsw-shell-smoke.XXXXXX")"
capture_file="$work_dir/output.log"
flash_image="$work_dir/flash.bin"

cleanup()
{
	[[ "${KFSW_KEEP_TEST_OUTPUT:-0}" == 1 ]] || rm -rf -- "$work_dir"
}

trap cleanup EXIT

if [[ ! -x "$executable" ]]; then
    echo "ERROR: KFSW-Linux has not been built."
    echo "Run: $KFSW_ROOT/k-fsw/tools/build.sh linux"
    exit 1
fi

if ! grep -qx 'CONFIG_KFSW_CSP_UART_LINK_TEST=y' "$KFSW_BUILD_DIR/zephyr/.config"; then
	echo "ERROR: shell smoke requires tests/config/uart-link-test.conf"
	exit 1
fi

{
	# Echo is off by default; turn it on to see tab completion.
	printf 'param set echo_enabled 1\n'
	sleep 0.2
	printf 'pa\t g\t test_u32\n'
	# Two matches: Tab lists them one per line with their help.
	printf 'st\t\n'
	printf 'param \t\025\n'
	printf 'param li\t -h\n'
	printf 'param wh\t -h\n'
	printf 'ftp \t\025\n'
	printf '%s\n' \
		'help' \
		'status' \
		$'\033[A' \
		'time' \
		'version' \
		'resmon show' \
		'resmon threads' \
		'resmon threads 4' \
		'resmon threads 65535' \
		'resmon threads 65536' \
		'resmon threads -1' \
		'resmon threads 2x' \
		'comms uart info' \
		'param -h' \
		'param save -h' \
		'param whichtables' \
		'param get board_uid' \
		'param get mounted' \
		'param set csp_route_table "9/9 KISS"' \
		'csp routes' \
		'csp routes keep 0 1234' \
		$'\033[A\025' \
		'storage format 0 1234' \
		$'\033[A\025' \
		'param clear 0 1234' \
		$'\033[A\025' \
		'csp rdp 2' \
		'csp rdp 256' \
		'csp rdp' \
		'csp rdp 258' \
		'csp rdp' \
		'csp rdp 3' \
		'csp rdp' \
		'csp rdp -18446744073709551615' \
		'csp rdp' \
		'csp rdp 184467440737095516160' \
		'csp rdp' \
		'csp rdp bogus' \
		'csp rdp' \
		'csp rdp " -18446744073709551615"' \
		'csp rdp' \
		'csp rdp ""' \
		'csp rdp' \
		'csp rdp 1' \
		'csp rdp 0' \
		'comms uart test' \
		'comms uart test invalid' \
		'comms uart test 1' \
		'csp ping' \
		'param set csp_route_table bad-table' \
		'param get csp_route_table' \
		'param listall' \
		'param get test_u32' \
		'param set test_u32 1234' \
		'param get test_u32' \
		'param set board_node_id 2' \
		'param get missing' \
		'param save' \
		'param verify test_u32' \
		'param defaults' \
		'param verify test_u32' \
		'param get test_u32' \
		'param load' \
		'param get test_u32' \
		'param clear' \
		'storage info' \
		'storage test' \
		'ftp -h' \
		'csp -h' \
		'hk -h' \
		'ftp generate' \
		'ftp mkdir /selfnode' \
		'ftp ls /' \
		'ftp mkdir /tmp/scratch' \
		'ftp stat 1 /selfnode' \
		'ftp ls 1 /missing' \
		'ftp put 1 /selfnode/a.bin /selfnode/b.bin' \
		'log test'
} |
	"$executable" --uart_stdinout --stop_at=5.0 --no-color \
		-flash="$flash_image" >"$capture_file" 2>&1

cat "$capture_file"

expected_output=(
	'UART link test: NO_RESPONSE interface=KISS'
	'delta malformed=0 drops=0'
	'cause: undetermined'
	"UART link test: no interface 'invalid'"
	"UART link test: no interface '1'"
	'Every parameter of a node, with its value: listall [node]'
	'The tables a node carries, without values: whichtables [node]'
	'Save persistent parameters to storage'
	'param listall  -h'
	'param whichtables  -h'
	"  status   : Show status, here or on a node: status [node]"
	"  storage  : Filesystem storage commands."
    '@BOOT '
    '@READY '
    # Not anchored to the prompt, which has colour codes.
    'param  get  test_u32'
    # Off by default, and the test turned it on for the completion check above.
    'echo_enabled = 1'
	'Available commands:'
	'csp      : CSP commands.'
	'ftp      : File transfer. Without a node, this node.'
	'param    : Parameter commands.'
	'status   : Show status, here or on a node: status [node]'
	'storage  : Filesystem storage commands.'
	'version  : Show build information: version'
    'K-FSW status'
    'revisions:'
    '  kfsw-libcsp: '
    '  kfsw-libparam: '
	'Role: flight'
	'Name: kfsw'
    'board: native_sim/native/64'
    'uptime_ms: '
    'monotonic_ms: '
    'monotonic_us: '
    # The resource monitor sweeps once at start-up, so it has numbers already.
    'state: sweeping'
    'worst_used: '
    'alert_at: 90%'
    'next: resmon threads 4'
    'No thread at offset 65535'
    # Every repository compiled into the image, not just the k-fsw version.
    'Revisions: app:'
    ' comms:'
    ' mod:'
    'Zephyr: 4.4.3'
    'Board: native_sim/native/64'
    'UART transport'
    'device: uart_1'
    'baudrate: 115200'
    'configuration: 8N1, flow control none'
    'ready: yes'
    'CSP interface: KISS'
    'CSP node: 1'
    # Listed as table, offset, name, with every core table in ID order.
    '  1  core     board'
    '  2  core     system'
    '  3  core     telemetry'
    '  4  core     csp'
    '  5  core     storage'
    ' 25  service  log'
    'board       0x00  board_node_id'
    # Strings render quoted, so an empty value reads as a value.
    'board       0x10  board_uid                         string  r     "kfsw-1"'
    'system      0x00  boot_delay_ms'
    'telemetry   0x00  tm_uptime_s'
    'test        0x08  test_u32'
    'log         0x00  log_level'
    'test_u32 = 42'
    'test_u32 = 1234'
    "set: parameter 'board_node_id' is read-only"
    "get: parameter 'missing' not found"
    'board_uid = "kfsw-1"'
    # A renamed parameter still answers to its former name (storage_mounted).
    'mounted = 1'
    # Staging a route leaves the active table alone.
    'csp_route_table = "9/9 KISS"'
    'Takes effect after reboot if saved.'
    '0/0 -> KISS direct'
    # Invalid remote targets still need the PIN masked in recalled lines.
    'csp routes keep 0 ****'
    'storage format 0 ****'
    'param clear 0 ****'
    "set: parameter 'csp_route_table' failed (-22)"
    '0/0 -> KISS direct'
    "1/$csp_host_bits -> LOOP direct"
    'CSP ping 1: success'
    'rtt_ms: '
	'Parameter snapshot save: PASS'
	'snapshot: matches'
	'Parameter snapshot verify: FAIL'
	'Parameter defaults: PASS (saved snapshot unchanged)'
	'test_u32 = 42'
	'Parameter snapshot load: PASS'
	'Parameter snapshot clear: PASS (RAM unchanged)'
	'K-FSW storage'
	'filesystem: LittleFS'
	'mount_point: /kfsw'
	'ready: yes'
	'total_bytes: '
	'Storage test: PASS'
	'  mkdir     : Create a directory'
	'Download from a remote node: get <node> <remote> <local>'
	'Upload to a remote node: put <node> <local> <remote>'
	'Identify a node, or this one when no node is given: ident [node]'
	'Ping a node, or this one when no node is given: ping [node]'
	'Forget a report: clear [node] <report> [--retry]'
	'generate - Create deterministic local data: generate <path> <bytes 0..32768>'
	'generate: wrong parameter count'
	'FTP mkdir 1 /selfnode: PASS'
	# The firmware slots and the RAM volume show in a listing of the root.
	'dir           0 boot'
	'dir           0 tmp'
	'FTP mkdir 1 /tmp/scratch: PASS'
	'tmp_total_bytes: 32768'
	'entries: '
	'FTP stat 1 /selfnode'
	'type: dir'
	'FTP ls 1 /missing: not found'
	'FTP put 1: transfers need two nodes'
    '[ERROR] K-FSW shell log test: error'
    '[WARNING] K-FSW shell log test: warning'
    '[INFO] K-FSW shell log test: info'
)

# A hosted thread has no MCU stack margin. Only report cycles with accounting.
cycles='n/a'
if grep -qx 'CONFIG_SCHED_THREAD_USAGE=y' "$KFSW_BUILD_DIR/zephyr/.config"; then
    cycles='[0-9]+'
fi
if [[ $(grep -Fc 'Invalid thread offset' "$capture_file") -ne 3 ||
      $(grep -Ec 'thread\[[0-9]+\] ' "$capture_file") -ne 8 ]]; then
    echo "SHELL RESULT: FAIL (thread page size or offset validation)"
    exit 1
fi
for index in {0..7}; do
    if ! grep -Eq "thread\[$index\] .+ prio=-?[0-9]+ state=[^ ]+ free_B=host cycles=$cycles" "$capture_file"; then
        echo "SHELL RESULT: FAIL (missing or invalid thread row $index)"
        exit 1
    fi
done

if [[ $(grep -Fc 'CSP RDP trace: 2' "$capture_file") -ne 9 ||
      $(grep -Fc 'level is 0 off, 1 errors, 2 with the protocol' "$capture_file") -ne 8 ]]; then
    echo "SHELL RESULT: FAIL"
    echo "  rejected RDP level changed the trace or was accepted"
    exit 1
fi
for level in 0 1; do
    grep -Fq "CSP RDP trace: $level" "$capture_file" || exit 1
done

if grep -Fq 'CSP peer:' "$capture_file"; then
    echo "SHELL RESULT: FAIL (unexpected UART peer setting)"
    exit 1
fi

for expected in "${expected_output[@]}"; do
    if ! grep -Fq "$expected" "$capture_file"; then
        echo "SHELL RESULT: FAIL"
        echo "  missing: $expected"
        exit 1
    fi
done

if [[ $(grep -Fc 'K-FSW status' "$capture_file") -ne 2 ]]; then
    echo "SHELL RESULT: FAIL"
    echo "  arrow-up did not recall status exactly once"
    exit 1
fi

# The list above can't tell one answer from an earlier one with the same text.
# In order: Tab completion, get, set, get, get after defaults, get after load.
values="$(tr -d '\r' <"$capture_file" | sed -n 's/^test_u32 = //p' | tr '\n' ' ')"
if [[ "$values" != "42 42 1234 1234 42 1234 " ]]; then
    echo "SHELL RESULT: FAIL"
    echo "  test_u32 read back as: $values"
    exit 1
fi

# Stored once by the good write and read back unchanged after the refused one.
if [[ $(grep -Fc 'csp_route_table = "9/9 KISS"' "$capture_file") -ne 2 ]]; then
    echo "SHELL RESULT: FAIL"
    echo "  a refused route table changed the stored one"
    exit 1
fi

# Both Tab and -h must show the transfer argument order.
if [[ $(grep -Fc 'Download from a remote node: get <node> <remote> <local>' "$capture_file") -lt 2 ]]; then
    echo "SHELL RESULT: FAIL"
    echo "  FTP argument hints missing from Tab or help"
    exit 1
fi

# The version comes from the build, so only check that one is printed.
if ! grep -Eq '^K-FSW: .+' "$capture_file"; then
	echo "SHELL RESULT: FAIL"
	echo "  version reported no image version"
	exit 1
fi

if grep -Eq '^  kfsw +:' "$capture_file"; then
	echo "SHELL RESULT: FAIL"
	echo "  kfsw must be a prompt, not a root command"
	exit 1
fi

# Run rejected commands separately so valid listings cannot mask a dispatch error.
negative_commands=(
    'param list'
    'param tables'
    'param listall 1 extra'
    'param whichtables 1 extra'
    'param listall invalid'
    'param whichtables invalid'
    'param listall 16384'
    'param whichtables 16384'
)
for index in "${!negative_commands[@]}"; do
    command="${negative_commands[$index]}"
    negative_capture="$work_dir/negative-$index.log"
    printf '%s\n' "$command" |
        "$executable" --uart_stdinout --stop_at=1.0 --no-color \
            -flash="$work_dir/negative-flash.bin" >"$negative_capture" 2>&1
    case "$index" in
        0|1) expected='Parameter commands.' ;;
        2|3) expected='wrong parameter count' ;;
        *) expected="CSP node must be in range 1..$csp_broadcast" ;;
    esac
    if ! grep -Fq "$expected" "$negative_capture" ||
        grep -Eq '0x00  board_node_id|core +board|parameter list failed|did not answer' "$negative_capture"; then
        echo "SHELL RESULT: FAIL: unexpected response to $command"
        cat "$negative_capture"
        exit 1
    fi
done

echo "SHELL RESULT: PASS"
