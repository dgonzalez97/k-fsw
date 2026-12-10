#!/usr/bin/env bash
set -Eeuo pipefail

if [[ $# != 1 && ( $# != 3 || "${2:-}" != "--builds" ) ]]; then
	echo "Usage: tools/release/verify.sh MANIFEST [--builds DIR]" >&2
	exit 2
fi
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
python="${KFSW_VENV_DIR:-$repo/../.venv}/bin/python"
[[ -x "$python" ]] || python=python3
manifest="$(realpath "$1")"
manifest_digest="$(sha256sum "$manifest")"
if [[ $# == 3 ]]; then
	builds="$3"
else
	version="$("$python" "$repo/tools/release/manifest.py" info "$manifest" --field version)"
	images="$("$python" "$repo/tools/release/manifest.py" info "$manifest" --field images)"
	SOURCE_DATE_EPOCH="$("$python" "$repo/tools/release/manifest.py" info "$manifest" --field source_date_epoch)"
	if [[ -n "$SOURCE_DATE_EPOCH" ]]; then
		export SOURCE_DATE_EPOCH
	else
		unset SOURCE_DATE_EPOCH
	fi
	if [[ -n "${KFSW_VERIFY_OUTPUT:-}" ]]; then
		builds="$(realpath -m "$KFSW_VERIFY_OUTPUT")"
	else
		temporary="$(mktemp -d -t kfsw-manifest-XXXXXX)"
		builds="$temporary/images"
		trap 'status=$?; if [[ $status == 0 ]]; then rm -rf -- "$temporary"; else echo "Verification diagnostics retained: $temporary" >&2; fi' EXIT
	fi
	options=()
	if ! [[ "$images" == *nucleo_f746zg-golden* ]]; then
		options+=(--without-f746)
	fi
	echo "Fresh verification build: $builds"
	KFSW_MANIFEST_INPUT="$manifest" bash "$repo/tools/release/build.sh" "$builds" "$version" "${options[@]}"
fi
if [[ "$(sha256sum "$manifest")" != "$manifest_digest" ]]; then
	echo "MISMATCH manifest.sha256: input manifest changed during verification" >&2
	exit 1
fi
"$python" "$repo/tools/release/manifest.py" verify "$manifest" --builds "$builds"
