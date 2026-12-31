#!/usr/bin/env bash
set -Eeuo pipefail

repo_dir="$(dirname "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")")"
workspace="$repo_dir"
while [[ "$workspace" != / && ! -d "$workspace/.west" ]]; do
	workspace="$(dirname "$workspace")"
done
if [[ "$workspace" == / ]]; then
	workspace="$(dirname "$repo_dir")"
fi

mode=apply
if [[ "${1:-}" == --check ]]; then
	mode=check
	shift
fi
if [[ $# -gt 1 || "${1:-}" == -* ]]; then
	echo "Usage: $0 [--check] [zephyr-directory]" >&2
	exit 2
fi
zephyr_dir="${1:-$workspace/zephyr}"
if [[ ! -d "$zephyr_dir" ]]; then
	echo "ERROR: Zephyr directory not found: $zephyr_dir" >&2
	exit 1
fi

diagnostic=''
check_patch()
{
	local status
	if diagnostic=$(git -C "$zephyr_dir" apply --check "$@" "$patch_file" 2>&1); then
		return 0
	else
		status=$?
	fi
	if [[ "$status" != 1 ]]; then
		printf '%s\n' "$diagnostic" >&2
		echo "ERROR: git could not check the Zephyr $patch_name patch in $zephyr_dir" >&2
		exit 1
	fi
	return 1
}

apply_patch()
{
	if check_patch --reverse; then
		echo "Zephyr $patch_name patch is already applied."
		return 0
	fi

	if ! check_patch; then
		printf '%s\n' "$diagnostic" >&2
		echo "ERROR: $zephyr_dir/$source_file conflicts with the Zephyr $patch_name patch." >&2
		echo "Inspect it with: git -C \"$zephyr_dir\" diff -- $source_file" >&2
		exit 1
	fi
	if [[ "$mode" == check ]]; then
		echo "ERROR: Zephyr $patch_name patch is not applied." >&2
		echo 'Apply it from the workspace root: ./k-fsw/tools/zephyr-patch.sh' >&2
		exit 1
	fi

	if ! git -C "$zephyr_dir" apply "$patch_file"; then
		echo "ERROR: git could not write the Zephyr $patch_name patch into $zephyr_dir" >&2
		exit 1
	fi
	echo "Zephyr $patch_name patch applied."
}

verify_storage()
{
	cmake -DZEPHYR_BASE="$zephyr_dir" -DKFSW_STORAGE_BACKEND="$backend" \
		-DKFSW_ACCEPT_PRISTINE="$1" -P "$repo_dir/cmake/verify-storage.cmake"
}

for backend in shell zms nvs; do
	if [[ "$backend" == shell ]]; then
		patch_name='shell Tab help'
		source_file=subsys/shell/shell.c
		patch_file="$repo_dir/patches/zephyr/shell-tab-help.patch"
	else
		patch_name="${backend^^} close error"
		source_file="subsys/kvss/$backend/$backend.c"
		patch_file="$repo_dir/patches/zephyr/$backend-close-error.patch"
	fi
	if [[ ! -f "$zephyr_dir/$source_file" || ! -r "$zephyr_dir/$source_file" ]]; then
		echo "ERROR: Zephyr ${patch_name%% *} source not found or unreadable: $zephyr_dir/$source_file" >&2
		exit 1
	fi
	if [[ ! -f "$patch_file" || ! -r "$patch_file" ]]; then
		echo "ERROR: Cannot read $patch_file" >&2
		exit 1
	fi
	if [[ "$backend" != shell ]]; then
		verify_storage ON
	fi
	apply_patch
	if [[ "$backend" != shell ]]; then
		verify_storage OFF
	fi
done
