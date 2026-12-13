#!/usr/bin/env bash
set -Eeuo pipefail

if [[ $# -lt 2 || $# -gt 3 || ! "$2" =~ ^[0-9A-Za-z][0-9A-Za-z.+_-]{0,39}$ ||
      ( $# == 3 && "$3" != "--without-f746" ) ]]; then
	echo "Usage: tools/release/build.sh OUT VERSION [--without-f746]" >&2
	exit 2
fi
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
output="$(realpath -m "$1")"
if [[ -e "$output" ]]; then
	echo "ERROR: build output must be a new directory: $output" >&2
	exit 1
fi
export KFSW_OUTPUT_ROOT="$output"
export KFSW_IMAGE_VERSION="$2"
export KFSW_PRISTINE=always
export KFSW_MCUBOOT_KEY="$repo/../bootloader/mcuboot/root-ec-p256.pem"
unset KFSW_BUILD_DIR KFSW_SYSBUILD KFSW_RELEASE_BUILD KFSW_CMAKE_ARGS KFSW_CONF_FILE
unset KFSW_EXTRA_CONF_FILE KFSW_EXTRA_DTC_OVERLAY_FILE KFSW_MCUBOOT_DTC_OVERLAY_FILE

python="${KFSW_VENV_DIR:-$repo/../.venv}/bin/python"
[[ -x "$python" ]] || python=python3
receipt_options=()
[[ $# != 3 ]] || receipt_options+=(--without-f746)
if [[ -n "${KFSW_MANIFEST_INPUT:-}" ]]; then
	receipt_options+=(--manifest "$KFSW_MANIFEST_INPUT")
fi
SOURCE_DATE_EPOCH="$("$python" "$repo/tools/release/manifest.py" prepare \
	--builds "$output" --version "$2" "${receipt_options[@]}")"
export SOURCE_DATE_EPOCH
fragment="$repo/config/profiles/release-manifest.conf"
for target in linux nucleo_l496zg; do
	KFSW_BUILD_DIR="$output/$target" KFSW_EXTRA_CONF_FILE="$fragment" \
		bash "$repo/tools/build.sh" "$target"
done
boards=(--board nucleo_l496zg)
[[ $# == 3 ]] || boards+=(--board nucleo_f746zg)
"$python" "$repo/tools/ci/golden.py" --build-dir "$output" --extra-conf "$fragment" "${boards[@]}"
"$python" "$repo/tools/release/manifest.py" finish \
	--builds "$output" --version "$2" "${receipt_options[@]}"
