#!/usr/bin/env bash
# Build and run must accept the same names before using one in a path.
kfsw_check_profile() {
	local directory="$1" name="$2"
	shift 2
	if [[ ! "$name" =~ ^[a-zA-Z0-9_][a-zA-Z0-9_-]*$ ]]; then
		echo "ERROR: --profile expects a profile name" >&2
		return 2
	fi
	if [[ ! -f "$directory/$name.conf" ]]; then
		echo "ERROR: unknown profile $name (see tools/build.sh --list-profiles)" >&2
		return 2
	fi
	if [[ " $* " == *" $name "* ]]; then
		echo "ERROR: duplicate profile $name" >&2
		return 2
	fi
}
