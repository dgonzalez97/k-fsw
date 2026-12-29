#!/usr/bin/env python3
"""List the suites a Twister run selected, and check that split runs add up."""

import collections
import json
from pathlib import Path
import sys


def suites(report):
    """Name and platform of every suite the report selected."""
    entries = json.loads(Path(report).read_text())["testsuites"]
    return sorted(
        f"{entry['name']} {entry['platform']}"
        for entry in entries
        if entry.get("status") not in ("filtered", "skipped")
    )


def check(plan, parts):
    """Return what the parts missed, repeated or added to the plan."""
    expected = set(Path(plan).read_text().splitlines())
    ran = collections.Counter(
        line for part in parts for line in Path(part).read_text().splitlines()
    )
    problems = [f"never ran: {name}" for name in sorted(expected - set(ran))]
    problems += [f"not in the plan: {name}" for name in sorted(set(ran) - expected)]
    problems += [
        f"ran {count} times: {name}" for name, count in sorted(ran.items()) if count > 1
    ]
    if not expected:
        problems.append("the plan is empty")
    print(f"UNIT PARTS: {len(ran)} of {len(expected)} suites in {len(parts)} parts")
    return problems


def main(arguments):
    if len(arguments) == 3 and arguments[0] == "list":
        output = Path(arguments[2])
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text("".join(f"{name}\n" for name in suites(arguments[1])))
        return 0
    if len(arguments) >= 3 and arguments[0] == "check":
        problems = check(arguments[1], arguments[2:])
        for problem in problems:
            print(f"ERROR: {problem}")
        print(f"UNIT PARTS RESULT: {'FAIL' if problems else 'PASS'}")
        return 1 if problems else 0
    print(
        "Usage: unit-parts.py list <report.json> <output> | check <plan> <part>...",
        file=sys.stderr,
    )
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
