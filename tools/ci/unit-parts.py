#!/usr/bin/env python3
"""List the suites a Twister run selected, and check that split runs add up."""

import collections
import json
from pathlib import Path
import sys


def suites(report, require_pass):
    """Plans can name future work. Only a passing result counts in a part."""
    entries = json.loads(Path(report).read_text())["testsuites"]
    selected = []
    for entry in entries:
        status = entry.get("status")
        if status in ("filtered", "skipped"):
            continue
        name = f"{entry['name']} {entry['platform']}"
        if require_pass and status != "passed":
            raise ValueError(f"{name}: expected passed, got {status!r}")
        selected.append(name)
    if require_pass and not selected:
        raise ValueError("no suites executed, check the selected platform and filters")
    return sorted(selected)


def check(plan, parts):
    """Return what the parts missed, repeated or added to the plan."""
    planned = collections.Counter(Path(plan).read_text().splitlines())
    expected = set(planned)
    ran = collections.Counter(
        line for part in parts for line in Path(part).read_text().splitlines()
    )
    problems = [f"never ran: {name}" for name in sorted(expected - set(ran))]
    problems += [f"not in the plan: {name}" for name in sorted(set(ran) - expected)]
    problems += [
        f"ran {count} times: {name}" for name, count in sorted(ran.items()) if count > 1
    ]
    problems += [f"duplicate in plan: {name}" for name in sorted(planned) if planned[name] > 1]
    if not expected:
        problems.append("the plan is empty")
    print(f"UNIT PARTS: {len(ran)} of {len(expected)} suites in {len(parts)} parts")
    return problems


def main(arguments):
    verify_only = len(arguments) == 2 and arguments[0] == "passed"
    if verify_only or (len(arguments) == 3 and arguments[0] in ("list", "passed")):
        try:
            names = suites(arguments[1], require_pass=arguments[0] == "passed")
        except (ValueError, KeyError, TypeError, OSError) as exc:
            print(f"ERROR: {arguments[1]}: {exc}", file=sys.stderr)
            return 1
        if verify_only:
            return 0
        output = Path(arguments[2])
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text("".join(f"{name}\n" for name in names))
        return 0
    if len(arguments) >= 3 and arguments[0] == "check":
        problems = check(arguments[1], arguments[2:])
        for problem in problems:
            print(f"ERROR: {problem}")
        print(f"UNIT PARTS RESULT: {'FAIL' if problems else 'PASS'}")
        return 1 if problems else 0
    print(
        "Usage: unit-parts.py list <plan.json> <output> | passed <report.json> [output] | check <plan> <part>...",
        file=sys.stderr,
    )
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
