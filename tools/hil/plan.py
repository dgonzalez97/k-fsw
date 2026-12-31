"""List a run.sh shape in Robot order without starting fixtures."""

import argparse
from itertools import groupby
import json
import os
from pathlib import Path
import sys

from robot.api import TestSuite
from robot.conf import RobotSettings
from robot.errors import DataError, Information
from robot.run import RobotFramework
from robot.utils.argumentparser import ArgFileParser, cmdline2list
import yaml

from test_descriptions import DescriptionError, DescriptionModifier, load_descriptions, run_check


ROOT = Path(__file__).resolve().parents[2]
HIL = ROOT / "tests/hil"
CATALOG = HIL / "catalog.yaml"


def filtered_tests(settings):
    # Robot merges the catalog tags before applying its selection expressions.
    suite = TestSuite.from_file_system(str(HIL))
    suite.visit(DescriptionModifier(CATALOG))
    # Keep the original physical tag even when --settag removes it after selection.
    suite.configure(**dict(settings.suite_config, set_tags=[], empty_suite_ok=True))
    return suite.all_tests


def needs_lock(shape, options, sources):
    if options.get("dryrun"):
        return False
    # The runner supplies one catalog modifier. Extra modifiers and custom
    # parsers can change which cases will actually run.
    custom = {"parser", "extension", "language", "parseinclude", "listener"}
    if sources != [str(HIL)] or len(options.get("prerunmodifier", [])) > 1 or custom & options.keys():
        return True
    if shape:
        return shape not in ("software", "terminal")
    # Another job can replace a rerun report before Robot reads it again.
    if "rerunfailed" in options or "rerunfailedsuites" in options:
        return True
    return any("physical" in test.tags for test in filtered_tests(RobotSettings(options)))


def emit_run(filters, lock, ids):
    # Keep each argument intact, including spaces, quotes and newlines.
    if any("\0" in arg for arg in filters):
        raise DataError("NUL in Robot arguments")
    print("bench" if lock else "offline", json.dumps(ids), *filters, sep="\0", end="\0")


def select(ids, settings):
    entries = {(row["suite"], row["test"]): row for row in load_descriptions(CATALOG)
               if "suite" in row}

    wanted = set(ids)
    if len(wanted) != len(ids):
        raise DescriptionError("duplicate --id")
    selected = []
    for test in filtered_tests(settings):
        row = entries[test.parent.name, test.name]
        if wanted and row["id"] not in wanted:
            continue
        selected.append((test, row))
    missing = wanted - {row["id"] for _, row in selected}
    if missing:
        raise DescriptionError("IDs outside this Robot selection: " + ", ".join(sorted(missing)))
    if not selected:
        raise DescriptionError("no Robot tests selected")
    return selected


def fixture(pair):
    test, row = pair
    return sorted(row["hardware"]), "destructive" in test.tags, "terminal" in test.tags


def plan(shape, selected):
    measured = [row["duration_s"] for _, row in selected if row["duration_s"] is not None]
    batches = []
    # Group only neighbours. Reordering hardware cases can change the installed image.
    for (hardware, destructive, tmux), cases in groupby(selected, fixture):
        batches.append({
            "hardware": hardware,
            "destructive": destructive,
            "tmux": tmux,
            "tests": [{"id": row["id"], "selector": test.full_name, "duration_s": row["duration_s"],
                       "preconditions": row["preconditions"]}
                      for test, row in cases],
        })
    return {
        "shape": shape,
        "test_count": len(selected),
        "measured_seconds": sum(measured) if measured else None,
        "unknown_durations": len(selected) - len(measured),
        "batches": batches,
    }


def main():
    parser = argparse.ArgumentParser(prog="tests/hil/run.sh --plan", allow_abbrev=False,
                                     add_help="--check-run" not in sys.argv)
    parser.add_argument("shape")
    parser.add_argument("--id", action="append", default=[], help="exact Robot catalog ID")
    parser.add_argument("--check-run", action="store_true", help=argparse.SUPPRESS)
    args, filters = parser.parse_known_args()
    try:
        if args.check_run:
            # Robot reads environment options first. Expand files once, since
            # a second read of --argumentfile STDIN would lose the filters.
            env = cmdline2list(os.environ.pop("ROBOT_OPTIONS", ""))
            filters = ArgFileParser(["--argumentfile", "-A"]).process(env + filters)
        options, sources = RobotFramework().parse_arguments([*filters, str(HIL)])
        if args.shape and sources != [str(HIL)]:
            parser.error("unexpected Robot data source")
        # Robot applies --settag after selection, before setup reads the fixture tags.
        if args.shape and args.shape not in ("software", "terminal") and "settag" in options:
            parser.error("--settag can change fixture checks on a physical bench")
        if not args.check_run and options.keys() - {"include", "exclude", "suite", "test"}:
            parser.error("planning accepts --include, --exclude, --suite and --test")
        report, status = run_check(CATALOG, [str(HIL)], repo_root=ROOT)
        if status:
            parser.exit(status, report)
        if args.check_run:
            ids = [row["id"] for _, row in select(args.id, RobotSettings(options))] if args.id else []
            emit_run(filters, needs_lock(args.shape, options, sources), ids)
            return
        selected = select(args.id, RobotSettings(options))
    except Information as info:
        if args.check_run:
            emit_run(filters, False, [])
            return
        parser.exit(0, str(info))
    except DescriptionError as error:
        if not args.shape:
            parser.exit(1, f"{error}\n")
        parser.error(str(error))
    except (DataError, ValueError) as error:
        parser.error(str(error))
    yaml.safe_dump(plan(args.shape, selected), sys.stdout, sort_keys=False, width=160)


if __name__ == "__main__":
    main()
