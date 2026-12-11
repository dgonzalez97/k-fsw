#!/usr/bin/env bash
set -Eeuo pipefail

repo_dir="$(dirname "$(dirname "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")")")"
cd "$repo_dir"

if ! command -v shellcheck >/dev/null 2>&1; then
	echo "ERROR: ShellCheck is required (sudo apt-get install shellcheck)" >&2
	exit 1
fi

sources="$(mktemp)"
trap 'rm -f -- "$sources"' EXIT
python3 - >"$sources" <<'PY'
from pathlib import Path
import re
import subprocess
import sys

tracked = subprocess.run(['git', 'ls-files', '-z', '--', 'tools/', 'tests/'],
                         check=True, stdout=subprocess.PIPE).stdout
for name in tracked.decode().split('\0'):
    if not name or 'third_party' in Path(name).parts:
        continue
    path = Path(name)
    if not path.is_file():
        raise ValueError(f'Missing tracked file: {name}')
    with path.open('rb') as stream:
        shebang = stream.readline()
    if path.suffix == '.sh' or re.match(rb'#!.*\b(?:bash|sh|dash|ksh)\b', shebang):
        sys.stdout.write(name + '\0')
PY
mapfile -d '' -t shell_sources <"$sources"
if [[ ${#shell_sources[@]} == 0 ]]; then
	echo "ERROR: no tracked shell sources" >&2
	exit 1
fi
echo "QUALITY: ShellCheck (${#shell_sources[@]} files)"
shellcheck --severity=warning "${shell_sources[@]}"
