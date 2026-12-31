"""Merge CodeChecker compilation databases, preserving distinct build variants."""

import argparse
import json
import shlex
import sys
from functools import cache
from pathlib import Path


def simple_command(command):
    """Recognize ordinary CMake commands that need no further syntax validation."""
    # Quoted compiler names can be empty. CMake also emits \" in -D values.
    # Leave quoted compilers, mixed quotes and other escapes to shlex.
    text = command.lstrip()
    if not text or text.startswith('"'):
        return False
    text = text.replace(r'\"', '')
    return "'" not in text and "\\" not in text and text.count('"') % 2 == 0


def command_key(entry, selected):
    """Validate every command, but only tokenize excluded ones if necessary."""
    if "arguments" in entry:
        arguments = entry["arguments"]
        if not isinstance(arguments, list) or not all(isinstance(arg, str) for arg in arguments):
            raise ValueError("invalid compilation arguments")
    else:
        command = entry.get("command")
        if not isinstance(command, str) or not command:
            raise ValueError("missing compilation command")
        if not selected and simple_command(command):
            return None
        arguments = shlex.split(command)
    if not arguments or not arguments[0]:
        raise ValueError("empty compiler command")
    return tuple(arguments) if selected else None


def source_paths(entry):
    if not isinstance(entry, dict):
        raise TypeError("invalid compilation entry")
    for field in ("file", "directory"):
        if not isinstance(entry.get(field), str) or not entry[field]:
            raise ValueError(f"missing {field}")
    directory = Path(entry["directory"])
    if not directory.is_absolute():
        raise ValueError("compilation directory must be absolute")
    return directory, directory / entry["file"]


def is_test(source, test_root):
    return (source.suffix == ".c" and source.is_relative_to(test_root)
            and "third_party" not in source.relative_to(test_root).parts)


def merge(databases, test_root=None):
    # Twister builds the same absolute sources in hundreds of different directories.
    resolve = cache(Path.resolve)
    seen = {}
    for path in databases:
        try:
            entries = json.loads(path.read_text())
            if not isinstance(entries, list):
                raise TypeError("expected a compilation database array")
            for entry in entries:
                directory, filename = source_paths(entry)
                source = resolve(filename)
                selected = test_root is None or is_test(source, test_root)
                command = command_key(entry, selected)
                if selected:
                    seen.setdefault((source, resolve(directory), command), entry)
        except (TypeError, ValueError) as exc:
            raise ValueError(f"{path}: {exc}") from exc
    return list(seen.values())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--databases", nargs="+", type=Path)
    inputs.add_argument("--tests-only", nargs=2, type=Path, metavar=("REPO", "TWISTER"))
    args = parser.parse_args()
    if args.tests_only:
        repo, twister = args.tests_only
        entries = merge(sorted(twister.rglob("compile_commands.json")), repo.resolve() / "tests")
    else:
        entries = merge(args.databases)
    with args.output.open("w") as stream:
        json.dump(entries, stream)
    print(len(entries))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as exc:
        sys.exit(f"ERROR: {exc}")
