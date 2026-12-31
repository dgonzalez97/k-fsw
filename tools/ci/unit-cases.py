"""Reconcile native Ztest cases across CI variants and hosted companion checks."""

import argparse
from collections import defaultdict
import json
from pathlib import Path
import subprocess
import sys

NATIVE64 = "native_sim/native/64"
UNIT = "k-fsw/tests/unit/"
# Twister scans sources that are absent from every binary on a given platform.
SCAN_ONLY = {
    # Old release fixture writer, never compiled into the current release.
    (UNIT + "services_param_persistence", NATIVE64, "v1_2_3_writer.write_fixture"),
    # Only the RTC variant runs at 32 bits. The no-RTC image runs at 64 bits.
    (UNIT + "platform_time", "native_sim/native", "platform_time.wallclock_absent"),
}
# These checks need more than one process booting from the same simulated flash.
HOSTED = {(UNIT + "services_boot_budget", NATIVE64, "boot_budget.hosted_" + case)
          for case in ("prepare", "boot", "refill", "entry_cut")}
RESTART = (UNIT + "services_fwu", NATIVE64, "services_fwu_restart.restart_is_idle_with_partial_image")

# File discovery includes cases that never link in some variants. Require
# evidence from each binary when a sibling cannot prove the same behaviour.
VARIANT_CASES = {
    (UNIT + "comms_uart_validation", "kfsw.comms.uart_open"):
        "comms_uart_validation.open_result_is_stable",
    (UNIT + "comms_uart_validation", "kfsw.comms.uart_duplicate_name"):
        "comms_uart_validation.duplicate_interface_name_is_rejected",
    # Golden executes outside slot0. Both binaries must check slot0 itself.
    **{(UNIT + "services_fwu", "kfsw.services.fwu." + image):
       "fwu_mcuboot.unconfirmed_primary_even_when_no_revert_is_reported"
       for image in ("mcuboot", "mcuboot_golden")},
    # The broadcast address changes with the CSP wire version.
    **{(UNIT + "services_fbo_schedule", "kfsw.services.fbo.schedule." + version):
       "fbo_schedule.only_unicast_destinations_can_be_scheduled"
       for version in ("csp1", "csp2")},
}

# Match each conditional runtime skip to a specific build that exercises it.
# Other variants (for example UART fault injection) are not interchangeable.
RUNS_IN = {
    "fwu_lite_client.real_rdp_read_respects_exchange_deadline": "fwu_lite_client.rdp",
    "fwu_lite_client.partial_flash_failure_status_and_owned_abort": "fwu_lite_client.small_buffer",
    "fbo_schedule.burst_refreshes_both_clocks_after_handler": "fbo.schedule.burst",
    "services_gndwdt.expiry_resets_the_node_once": "gndwdt.reset",
    "services_fwu.nothing_is_written_before_the_offset": "fwu",
    "boot_budget.scheduled_stable_refill": "boot_budget.stable",
    "boot_budget.stable_run_refills_a_spent_budget": "boot_budget",
}


def directory(path):
    parts = Path(path).parts
    for root in ("k-fsw/tests/unit", "kfsw-modules/tests"):
        prefix = Path(root).parts
        for start in range(len(parts) - len(prefix), -1, -1):
            if parts[start:start + len(prefix)] == prefix and ".." not in parts[start:]:
                return "/".join(parts[start:])
    raise ValueError(f"unrecognised unit source directory {path}")


def suites(reports, *, plan=False):
    selected = {}
    for report in reports:
        for suite in report["testsuites"]:
            if suite.get("status") in ("filtered", "skipped"):
                continue
            if not plan and suite["status"] != "passed":
                raise ValueError(f"{suite['name']}: expected a passing suite")
            name = suite["name"]
            key = (name, suite["platform"], directory(suite["path"]))
            if key in selected:
                raise ValueError(f"duplicate suite: {key}")
            cases = selected[key] = {}
            prefix = name + "."
            for test in suite["testcases"]:
                identifier = test["identifier"]
                if not identifier.startswith(prefix) or identifier == prefix:
                    raise ValueError(f"invalid case identifier {identifier}")
                case = identifier[len(prefix):]
                if case in cases:
                    raise ValueError(f"duplicate case: {identifier}")
                status = test.get("status")
                if not plan and status not in ("passed", "skipped"):
                    raise ValueError(f"{identifier}: unexpected case status {status}")
                cases[case] = status
            if not plan and "passed" not in cases.values():
                raise ValueError(f"{name} {key[1]}: no passing cases")
    return selected


def evidence(key, scenario, passed):
    if key in HOSTED:
        return "boot-budget-smoke.sh"
    if key == RESTART:
        return "check_recovery.py"
    case = key[2]
    # The reset image explicitly skips all non-reset cases via a ZTEST_RULE.
    if scenario == "kfsw.services.gndwdt.reset" and case.startswith("services_gndwdt."):
        return next((s for s in sorted(passed) if s in {
            "kfsw.services.gndwdt", "kfsw.services.gndwdt.events", "kfsw.services.gndwdt.parameters"
        }), None)
    if case in RUNS_IN:
        target = "kfsw.services." + RUNS_IN[case]
        if target in passed:
            return target
    return None


def check(plan, reports, revision, boot_budget, restart):
    planned = suites([plan], plan=True)
    ran = suites(reports)
    if not planned or not revision:
        raise ValueError("empty plan or revision")
    if planned.keys() != ran.keys():
        raise ValueError(f"suites differ: missing {sorted(planned.keys() - ran.keys())}, "
                         f"unexpected {sorted(ran.keys() - planned.keys())}")

    # Discovery scans every source. Each build links only its selected variants.
    expected = {(source, platform, case) for (_, platform, source), cases in planned.items()
                for case in cases} - SCAN_ONLY
    if not expected:
        raise ValueError("empty plan")
    problems = []
    passed = defaultdict(set)
    skips = []
    for (name, platform, source), cases in ran.items():
        for (root, family), required_case in VARIANT_CASES.items():
            if source == root and (name == family or name.startswith(family + ".")):
                if cases.get(required_case) != "passed":
                    problems.append(f"missing variant pass: {name} {platform} {required_case}")
        for case, status in cases.items():
            key = (source, platform, case)
            if status == "passed":
                passed[key].add(name)
            else:
                skips.append((key, name))

    required = expected | {key for key, _ in skips}
    if required & HOSTED and boot_budget != revision:
        problems.append("missing or stale boot budget receipt")
    if RESTART in required and restart != revision:
        problems.append("missing or stale FWU restart receipt")
    for key in sorted(expected - passed.keys() - HOSTED - {RESTART}):
        problems.append("missing pass: " + " ".join(key))
    for key, name in sorted(skips):
        label = f"{name} {key[1]} {key[2]}"
        match = evidence(key, name, passed[key])
        if not match:
            problems.append(f"unresolved skip: {label}")
        else:
            print(f"UNIT SKIP: {label} -> {match}")
    if problems:
        raise ValueError("\n".join(problems))
    print(f"UNIT CASES: {len(ran)} configurations, {len(expected)} cases by platform, "
          f"{len(skips)} skips accounted for")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plan", type=Path, required=True)
    parser.add_argument("--boot-budget", type=Path, required=True)
    parser.add_argument("--restart", type=Path, required=True)
    parser.add_argument("reports", type=Path, nargs="+")
    args = parser.parse_args()
    revision = subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=Path(__file__).resolve().parent, text=True).strip()
    check(json.loads(args.plan.read_text()), (json.loads(p.read_text()) for p in args.reports),
          revision, args.boot_budget.read_text().strip(), args.restart.read_text().strip())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, TypeError, KeyError, subprocess.CalledProcessError) as error:
        sys.exit(f"UNIT CASES: FAIL {error}")
