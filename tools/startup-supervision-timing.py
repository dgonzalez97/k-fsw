#!/usr/bin/env python3
"""Summarise startup supervision timing captures into candidate limits.

A capture is the console output of a CONFIG_KFSW_HEALTH_TIMING image after
`health timing`, preceded by @META lines that say what was measured:

    @META fingerprint=<image or source hash>
    @META profile=<board and profile>
    @META clock=<clock domain, e.g. native_sim or nucleo-hsi>
    @META workload=<what ran, e.g. fresh-persistence, restored, csp-timeouts>
    @TIMING begin samples=N overflow=M
    @TIMING stage id=1 name=identity budget_ms=1000 duration_ms=12
    ...
    @TIMING takeover_ms=3
    @TIMING evaluations=40 late_max_ms=1 duration_max_us=80
    @TIMING queue_gap_max_ms=251
    @TIMING end

Every capture in one run must share fingerprint, profile and clock; a capture
that is incomplete, truncated (overflow) or mismatched is rejected, not
averaged in. The output records observed maxima and a candidate limit per
stage (maximum x margin, rounded up). Each sample is judged against its own
budget. A stage whose samples had different budgets reports budget_ms and
candidate_ms as null. boot_delay never gets a candidate: its budget follows
the configured delay. Observed maxima are not worst-case
guarantees, and host captures say nothing about MCU flash latency or the
physical watchdog bounds: the candidates are proposals for owner approval.
"""

import argparse
import json
import math
import pathlib
import re
import sys

META_KEYS = ("fingerprint", "profile", "clock", "workload")
SHARED_KEYS = ("fingerprint", "profile", "clock")
META = re.compile(r"@META (\w+)=(\S+)")
BEGIN = re.compile(r"@TIMING begin samples=(\d+) overflow=(\d+)")
STAGE = re.compile(r"@TIMING stage id=(\d+) name=(\S+) budget_ms=(\d+) duration_ms=(\d+)")
TAKEOVER = re.compile(r"@TIMING takeover_ms=(\d+)")
EVALUATION = re.compile(r"@TIMING evaluations=(\d+) late_max_ms=(\d+) duration_max_us=(\d+)")
QUEUE = re.compile(r"@TIMING queue_gap_max_ms=(\d+)")
END = re.compile(r"@TIMING end")


class CaptureError(ValueError):
    """A capture that cannot be used as evidence."""


def parse(text, source="capture"):
    meta = {}
    capture = None
    for line in text.splitlines():
        if match := META.search(line):
            meta[match.group(1)] = match.group(2)
        elif match := BEGIN.search(line):
            capture = {"samples": int(match.group(1)), "overflow": int(match.group(2)),
                       "stages": []}
        elif capture is None:
            continue
        elif match := STAGE.search(line):
            capture["stages"].append({
                "id": int(match.group(1)), "name": match.group(2),
                "budget_ms": int(match.group(3)), "duration_ms": int(match.group(4))})
        elif match := TAKEOVER.search(line):
            capture["takeover_ms"] = int(match.group(1))
        elif match := EVALUATION.search(line):
            capture["evaluations"] = int(match.group(1))
            capture["late_max_ms"] = int(match.group(2))
            capture["duration_max_us"] = int(match.group(3))
        elif match := QUEUE.search(line):
            capture["queue_gap_max_ms"] = int(match.group(1))
        elif END.search(line):
            capture["complete"] = True
            break

    if capture is None:
        raise CaptureError(f"{source}: no @TIMING begin line")
    if not capture.get("complete"):
        raise CaptureError(f"{source}: no @TIMING end line; the capture is incomplete")
    missing = [key for key in META_KEYS if key not in meta]
    if missing:
        raise CaptureError(f"{source}: missing metadata {', '.join(missing)}")
    for key in ("takeover_ms", "evaluations", "queue_gap_max_ms"):
        if key not in capture:
            raise CaptureError(f"{source}: missing {key}")
    if len(capture["stages"]) != capture["samples"]:
        raise CaptureError(f"{source}: {capture['samples']} samples announced, "
                           f"{len(capture['stages'])} present")
    if capture["overflow"]:
        raise CaptureError(f"{source}: {capture['overflow']} stages overflowed the sample "
                           "store; raise CONFIG_KFSW_HEALTH_TIMING_SAMPLES")
    del capture["complete"]
    capture["meta"] = meta
    capture["source"] = source
    return capture


def candidate(observed_ms, margin, step_ms):
    return max(step_ms, int(math.ceil(observed_ms * margin / step_ms)) * step_ms)


def summarise(captures, margin=2.0, step_ms=100):
    if not captures:
        raise CaptureError("no captures")
    first = captures[0]["meta"]
    for capture in captures[1:]:
        for key in SHARED_KEYS:
            if capture["meta"][key] != first[key]:
                raise CaptureError(
                    f"{capture['source']}: {key} {capture['meta'][key]!r} differs from "
                    f"{first[key]!r}; summarise one image, profile and clock at a time")

    stages = {}
    for capture in captures:
        for stage in capture["stages"]:
            entry = stages.setdefault(stage["name"], {
                "id": stage["id"], "budget_ms": stage["budget_ms"], "samples": 0,
                "max_ms": 0, "candidate_ms": None, "over_budget": False})
            entry["samples"] += 1
            entry["max_ms"] = max(entry["max_ms"], stage["duration_ms"])
            entry["over_budget"] |= stage["duration_ms"] > stage["budget_ms"]
            if stage["budget_ms"] != entry["budget_ms"]:
                entry["budget_ms"] = None
    for name, entry in stages.items():
        if entry["budget_ms"] is not None and name != "boot_delay":
            entry["candidate_ms"] = candidate(entry["max_ms"], margin, step_ms)

    seen = sorted({stage for capture in captures for stage in
                   (s["name"] for s in capture["stages"])})
    return {
        "status": "proposal; observed maxima are not worst-case guarantees",
        "meta": {key: first[key] for key in SHARED_KEYS},
        "workloads": sorted({capture["meta"]["workload"] for capture in captures}),
        "captures": [capture["source"] for capture in captures],
        "margin": margin,
        "stages": dict(sorted(stages.items(), key=lambda item: item[1]["id"])),
        "stages_seen": seen,
        "takeover_max_ms": max(c["takeover_ms"] for c in captures),
        "evaluation_late_max_ms": max(c.get("late_max_ms", 0) for c in captures),
        "evaluation_duration_max_us": max(c.get("duration_max_us", 0) for c in captures),
        "queue_gap_max_ms": max(c["queue_gap_max_ms"] for c in captures),
        "queue_deadline_candidate_ms": candidate(
            max(c["queue_gap_max_ms"] for c in captures), margin, step_ms),
        "not_covered": [
            "MCU flash latency and physical watchdog timeout bounds (HIL only)",
            "interference beyond the recorded workloads",
        ],
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("captures", nargs="+", type=pathlib.Path)
    parser.add_argument("--margin", type=float, default=2.0,
                        help="candidate = observed maximum x margin (default 2.0)")
    parser.add_argument("--step-ms", type=int, default=100,
                        help="round candidates up to this step (default 100)")
    args = parser.parse_args(argv)
    if args.margin < 1.0 or args.step_ms <= 0:
        parser.error("margin must be at least 1 and step positive")
    try:
        captures = [parse(path.read_text(errors="replace"), str(path))
                    for path in args.captures]
        summary = summarise(captures, args.margin, args.step_ms)
    except (OSError, CaptureError) as error:
        print(f"TIMING: REJECTED - {error}", file=sys.stderr)
        return 1
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
