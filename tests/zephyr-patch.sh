#!/usr/bin/env bash
set -Eeuo pipefail

repo_dir="$(dirname "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")")"
# CI fetches the pinned commit without necessarily fetching its tag.
zephyr_revision=ccb1311ba005f33b66cba15da2a20c74a33feb07
if [[ $# -gt 1 ]]; then
	echo "Usage: $0 [pristine-shell.c]" >&2
	exit 2
fi
if ! command -v patch >/dev/null 2>&1; then
	echo 'ERROR: patch is required' >&2
	exit 1
fi
work_dir="$(mktemp -d /tmp/kfsw-zephyr-patch.XXXXXX)"
trap 'rm -rf -- "$work_dir"' EXIT

storage_backends=(zms nvs)
mkdir -p "$work_dir/zephyr/subsys/shell" "$work_dir/.west" "$work_dir/k-fsw/cmake" \
	"$work_dir/k-fsw/tools/ci" "$work_dir/k-fsw/patches/zephyr"
cp "$repo_dir/cmake/verify-storage.cmake" "$work_dir/k-fsw/cmake/"
cp "$repo_dir/tools/zephyr-patch.sh" "$work_dir/k-fsw/tools/"
cp "$repo_dir/tools/ci/all.sh" "$work_dir/k-fsw/tools/ci/"
cp "$repo_dir/patches/zephyr/"*.patch "$work_dir/k-fsw/patches/zephyr/"
if [[ $# == 1 ]]; then
	cp "$1" "$work_dir/zephyr/subsys/shell/shell.c"
elif ! git -C "$repo_dir/../zephyr" show "$zephyr_revision:subsys/shell/shell.c" \
	> "$work_dir/zephyr/subsys/shell/shell.c"; then
	echo 'ERROR: cannot read shell.c at the pinned Zephyr revision; pass a pristine shell.c' >&2
	exit 1
fi
cp "$work_dir/zephyr/subsys/shell/shell.c" "$work_dir/pristine.c"
git -C "$repo_dir/../zephyr" show "$zephyr_revision:VERSION" > "$work_dir/zephyr/VERSION"
check_storage()
{
	cmake -DZEPHYR_BASE="$work_dir/zephyr" -DKFSW_STORAGE_BACKEND="$1" \
		-P "$repo_dir/cmake/verify-storage.cmake"
}

expect_diagnostic()
{
	# CMake can wrap a diagnostic in the middle of the expected phrase.
	if ! tr -s '[:space:]' ' ' < "$2" | grep -Fq "$1"; then
		cat "$2" >&2
		echo "PATCH RESULT: FAIL (missing diagnostic: $1)" >&2
		exit 1
	fi
}

reject_storage()
{
	local expected="${3:-${1^^} storage requires Zephyr v4.4.3}"
	if check_storage "$1" >"$work_dir/check-storage.log" 2>&1; then
		echo "PATCH RESULT: FAIL (CMake accepted $2 for ${1^^})"
		exit 1
	fi
	expect_diagnostic "$expected" "$work_dir/check-storage.log"
}

for backend in "${storage_backends[@]}"; do
	source_file="subsys/kvss/$backend/$backend.c"
	mkdir -p "$work_dir/zephyr/subsys/kvss/$backend" "$work_dir/expected/subsys/kvss/$backend"
	git -C "$repo_dir/../zephyr" show "$zephyr_revision:$source_file" > "$work_dir/zephyr/$source_file"
	cp "$work_dir/zephyr/$source_file" "$work_dir/pristine-$backend.c"
	cp "$work_dir/zephyr/$source_file" "$work_dir/expected/$source_file"
	patch --batch --fuzz=0 -p1 -d "$work_dir/expected" < "$repo_dir/patches/zephyr/$backend-close-error.patch"
	reject_storage "$backend" "pristine source"
done

mkdir -p "$work_dir/expected/subsys/shell"
cp "$work_dir/pristine.c" "$work_dir/expected/subsys/shell/shell.c"
patch --batch --fuzz=0 -p1 -d "$work_dir/expected" < "$repo_dir/patches/zephyr/shell-tab-help.patch"
if cmp -s "$work_dir/pristine.c" "$work_dir/expected/subsys/shell/shell.c"; then
	echo 'PATCH RESULT: FAIL (expected fixture is unchanged)'
	exit 1
fi
grep -F 'tab_item_print(sh, match->syntax, match->help, longest);' \
	"$work_dir/expected/subsys/shell/shell.c" >/dev/null

release_python="${KFSW_TEST_PYTHON:-$repo_dir/../.venv/bin/python3}"
[[ -x "$release_python" ]] || release_python=python3
"$release_python" -B - "$repo_dir" "$work_dir" "${storage_backends[@]}" <<'PYTHON'
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
from types import SimpleNamespace

repo, work = map(Path, sys.argv[1:3])
storage_files = [f"subsys/kvss/{name}/{name}.c" for name in sys.argv[3:]]
files = ["subsys/shell/shell.c", *storage_files]
sys.path.insert(0, str(repo / "tools"))
spec = importlib.util.spec_from_file_location("release", repo / "tools/release.py")
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)
release.REPO = work / "k-fsw"
release.WORKSPACE = work
revision = "a" * 40
os.environ["KFSW_RELEASE_SOURCE"] = revision
project = SimpleNamespace(name="zephyr", path="zephyr", url="fixture", abspath=work / "zephyr")
release.projects = lambda: [project]
frozen = {"manifest": {"projects": [{"name": "zephyr", "path": "zephyr", "url": "fixture", "revision": revision}]}}
original_run = release.run
changed = ""

def fixture_run(*args, cwd=work):
    if args[0] == "git":
        if args[1] == "rev-parse":
            return revision
        if args[1] == "diff":
            return changed if cwd == project.abspath else ""
        if args[1] == "ls-files":
            return ""
        if args[1] == "apply":
            return original_run(*args, cwd=cwd)
        raise AssertionError(args)
    return original_run(*args, cwd=cwd)

release.run = fixture_run
original_check_output = subprocess.check_output
pristine = {name: (work / "zephyr" / name).read_bytes() for name in files}
head_files = {f"HEAD:{name}": contents for name, contents in pristine.items()}

def fixture_check_output(args, **kwargs):
    if args[:2] == ["git", "show"]:
        return head_files[args[2]]
    return original_check_output(args, **kwargs)

subprocess.check_output = fixture_check_output
try:
    release.source_state(frozen)
except subprocess.CalledProcessError:
    pass
else:
    raise AssertionError("release accepted clean unpatched Zephyr")
for name in files:
    shutil.copy(work / "expected" / name, work / "zephyr" / name)
changed = "".join(name + "\0" for name in files)
assert release.source_state(frozen) == {"k-fsw": revision, "zephyr": revision}
for missing in storage_files:
    (work / "zephyr" / missing).write_bytes(pristine[missing])
    changed = "".join(name + "\0" for name in files if name != missing)
    try:
        release.source_state(frozen)
    except subprocess.CalledProcessError:
        pass
    else:
        raise AssertionError(f"release accepted unpatched {missing}")
    shutil.copy(work / "expected" / missing, work / "zephyr" / missing)
# This workspace already carries the shell patch in its private baseline.
head_files["HEAD:subsys/shell/shell.c"] = (work / "expected/subsys/shell/shell.c").read_bytes()
changed = "".join(name + "\0" for name in storage_files)
assert release.source_state(frozen) == {"k-fsw": revision, "zephyr": revision}

changed += "unrelated.txt\0"
try:
    release.source_state(frozen)
except ValueError as error:
    assert "source tree is dirty: unrelated.txt" in str(error), error
else:
    raise AssertionError("release accepted unrelated dirt")
shell = work / "zephyr/subsys/shell/shell.c"
shell.write_text(shell.read_text() + "\n/* unrelated edit */\n")
changed = "".join(name + "\0" for name in files)
try:
    release.source_state(frozen)
except ValueError as error:
    assert "source differs from approved patches" in str(error), error
else:
    raise AssertionError("release accepted unrelated same-file dirt")
for name, contents in pristine.items():
    (work / "zephyr" / name).write_bytes(contents)
print("RELEASE PATCH RESULT: PASS")
PYTHON

if "$work_dir/k-fsw/tools/ci/all.sh" > "$work_dir/ci.log" 2>&1; then
	echo 'PATCH RESULT: FAIL (CI accepted an unpatched tree)'
	exit 1
fi
grep -F 'ERROR: Zephyr shell Tab help patch is not applied' "$work_dir/ci.log"
grep -F './k-fsw/tools/zephyr-patch.sh' "$work_dir/ci.log"
cmp "$work_dir/pristine.c" "$work_dir/zephyr/subsys/shell/shell.c"

"$work_dir/k-fsw/tools/zephyr-patch.sh"
cmp "$work_dir/expected/subsys/shell/shell.c" "$work_dir/zephyr/subsys/shell/shell.c"
cp "$work_dir/zephyr/subsys/shell/shell.c" "$work_dir/after-first.c"
for backend in "${storage_backends[@]}"; do
	source_file="subsys/kvss/$backend/$backend.c"
	cmp "$work_dir/expected/$source_file" "$work_dir/zephyr/$source_file"
	check_storage "$backend"
done

"$work_dir/k-fsw/tools/zephyr-patch.sh" > "$work_dir/repeat.log"
grep -F 'already applied' "$work_dir/repeat.log"
cmp "$work_dir/after-first.c" "$work_dir/zephyr/subsys/shell/shell.c"
"$work_dir/k-fsw/tools/zephyr-patch.sh" --check
cmp "$work_dir/after-first.c" "$work_dir/zephyr/subsys/shell/shell.c"

for backend in "${storage_backends[@]}"; do
	source_file="subsys/kvss/$backend/$backend.c"
	source_path="$work_dir/zephyr/$source_file"
	cmp "$work_dir/expected/$source_file" "$source_path"
	cp "$work_dir/pristine-$backend.c" "$source_path"
	if "$work_dir/k-fsw/tools/zephyr-patch.sh" --check > "$work_dir/$backend-missing.log" 2>&1; then
		echo "PATCH RESULT: FAIL (missing ${backend^^} correction accepted)"
		exit 1
	fi
	grep -F "${backend^^} close error patch is not applied" "$work_dir/$backend-missing.log"
	cmp "$work_dir/pristine-$backend.c" "$source_path"
	"$work_dir/k-fsw/tools/zephyr-patch.sh"
	cmp "$work_dir/expected/$source_file" "$source_path"

	printf '\n/* unexpected source */\n' >> "$source_path"
	reject_storage "$backend" "modified source"
	# CMake checks only the backend selected by this image.
	for other in "${storage_backends[@]}"; do
		if [[ "$other" != "$backend" ]]; then
			check_storage "$other"
		fi
	done
	cp "$source_path" "$work_dir/conflict-$backend.c"
	if "$work_dir/k-fsw/tools/zephyr-patch.sh" > "$work_dir/$backend-conflict.log" 2>&1; then
		echo "PATCH RESULT: FAIL (unexpected ${backend^^} source accepted)"
		exit 1
	fi
	expect_diagnostic "conflicts with the pinned Zephyr ${backend^^} close error patch" \
		"$work_dir/$backend-conflict.log"
	cmp "$work_dir/conflict-$backend.c" "$source_path"
	cp "$work_dir/expected/$source_file" "$source_path"
done

cp "$work_dir/zephyr/VERSION" "$work_dir/pinned-version"
printf '%s\n' 'VERSION_MAJOR = 5' > "$work_dir/zephyr/VERSION"
for backend in "${storage_backends[@]}"; do
	reject_storage "$backend" "wrong Zephyr version" "requires pinned Zephyr v4.4.3"
done
if "$work_dir/k-fsw/tools/zephyr-patch.sh" --check > "$work_dir/version.log" 2>&1; then
	echo 'PATCH RESULT: FAIL (unexpected Zephyr version accepted)'
	exit 1
fi
expect_diagnostic 'requires pinned Zephyr v4.4.3' "$work_dir/version.log"
for backend in "${storage_backends[@]}"; do
	source_file="subsys/kvss/$backend/$backend.c"
	cmp "$work_dir/expected/$source_file" "$work_dir/zephyr/$source_file"
done
cp "$work_dir/pinned-version" "$work_dir/zephyr/VERSION"

printf '%s\n' 'conflicting shell source' > "$work_dir/zephyr/subsys/shell/shell.c"
for backend in "${storage_backends[@]}"; do
	check_storage "$backend"
done
cp "$work_dir/zephyr/subsys/shell/shell.c" "$work_dir/conflict.c"
if "$work_dir/k-fsw/tools/zephyr-patch.sh" > "$work_dir/conflict.log" 2>&1; then
	echo 'PATCH RESULT: FAIL (conflicting source accepted)'
	exit 1
fi
grep -F 'conflicts with the Zephyr shell Tab help patch.' "$work_dir/conflict.log"
cmp "$work_dir/conflict.c" "$work_dir/zephyr/subsys/shell/shell.c"

if "$work_dir/k-fsw/tools/zephyr-patch.sh" --check "$work_dir/absent" > "$work_dir/missing.log" 2>&1; then
	echo 'PATCH RESULT: FAIL (missing directory accepted)'
	exit 1
fi
grep -F 'Zephyr directory not found' "$work_dir/missing.log"
mv "$work_dir/zephyr/subsys/shell/shell.c" "$work_dir/conflict-source.c"
if "$work_dir/k-fsw/tools/zephyr-patch.sh" --check > "$work_dir/source.log" 2>&1; then
	echo 'PATCH RESULT: FAIL (missing source accepted)'
	exit 1
fi
grep -F 'Zephyr shell source not found' "$work_dir/source.log"
cp "$work_dir/pristine.c" "$work_dir/zephyr/subsys/shell/shell.c"
mv "$work_dir/k-fsw/patches/zephyr/shell-tab-help.patch" "$work_dir/saved.patch"
if "$work_dir/k-fsw/tools/zephyr-patch.sh" --check > "$work_dir/unreadable.log" 2>&1; then
	echo 'PATCH RESULT: FAIL (unreadable patch accepted)'
	exit 1
fi
grep -F 'Cannot read' "$work_dir/unreadable.log"
printf '%s\n' 'invalid patch' > "$work_dir/k-fsw/patches/zephyr/shell-tab-help.patch"
if "$work_dir/k-fsw/tools/zephyr-patch.sh" --check > "$work_dir/git.log" 2>&1; then
	echo 'PATCH RESULT: FAIL (invalid patch accepted)'
	exit 1
fi
grep -E 'error:|fatal:' "$work_dir/git.log"
grep -F 'git could not check' "$work_dir/git.log"
if grep -F 'conflicts' "$work_dir/git.log"; then
	echo 'PATCH RESULT: FAIL (git error reported as conflict)'
	exit 1
fi
cmp "$work_dir/pristine.c" "$work_dir/zephyr/subsys/shell/shell.c"

cp "$work_dir/saved.patch" "$work_dir/k-fsw/patches/zephyr/shell-tab-help.patch"
mkdir "$work_dir/bin"
cat > "$work_dir/bin/git" <<'SH'
#!/usr/bin/env bash
printf '%s\n' 'fatal: detected dubious ownership in repository' >&2
exit 128
SH
chmod +x "$work_dir/bin/git"
if PATH="$work_dir/bin:$PATH" \
	"$work_dir/k-fsw/tools/zephyr-patch.sh" --check > "$work_dir/owner.log" 2>&1; then
	echo 'PATCH RESULT: FAIL (ownership error accepted)'
	exit 1
fi
grep -F 'dubious ownership' "$work_dir/owner.log"
grep -F 'git could not check' "$work_dir/owner.log"
if grep -E 'conflicts|Apply it from' "$work_dir/owner.log"; then
	echo 'PATCH RESULT: FAIL (ownership error misreported)'
	exit 1
fi
cmp "$work_dir/pristine.c" "$work_dir/zephyr/subsys/shell/shell.c"

echo 'PATCH RESULT: PASS'
