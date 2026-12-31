"""Case coverage is checked on the combined CI run, never on a focused subset."""

import contextlib
import io
from pathlib import Path
import runpy
import unittest

audit = runpy.run_path(str(Path(__file__).resolve().parents[1] / "tools/ci/unit-cases.py"))
REV = "a" * 40
OTHER = "b" * 40
NATIVE32 = "native_sim/native"
NATIVE64 = "native_sim/native/64"


def report(suite="base", status="passed", *, root="services_command", name="command.once",
           platform=NATIVE64):
    entry = {"path": f"../../workspace/k-fsw/tests/unit/{root}", "platform": platform,
             "name": suite, "status": "passed",
             "testcases": [{"identifier": suite + ".other", "status": "passed"},
                           {"identifier": suite + "." + name, "status": status}]}
    return {"testsuites": [entry]}


def combine(*reports):
    return {"testsuites": [s for part in reports for s in part["testsuites"]]}


class NativeCases(unittest.TestCase):
    def check(self, *parts, plan=None, boot=REV, restart=REV):
        with contextlib.redirect_stdout(io.StringIO()) as log:
            audit["check"](plan or combine(*parts), parts, REV, boot, restart)
        return log.getvalue()

    def test_skip_resolved_across_parts(self):
        def variant(suffix, status="passed", **kwargs):
            return report("kfsw.services.fbo.schedule" + suffix, status, root="services_fbo_schedule",
                          name="fbo_schedule.burst_refreshes_both_clocks_after_handler", **kwargs)
        skipped = variant("", "skipped")
        self.assertIn("-> kfsw.services.fbo.schedule.burst", self.check(skipped, variant(".burst")))
        for other in (variant(".ram"), variant(".burst", "skipped"), variant(".burst", platform=NATIVE32)):
            with self.subTest(other=other), self.assertRaisesRegex(ValueError, "unresolved skip"):
                self.check(skipped, other)

    def test_other_variants_do_not_mask_runtime_skip(self):
        self.assertRaisesRegex(ValueError, "unresolved skip", self.check,
                               report("uart_open.success", "skipped"), report("uart_open.first"))

    def test_each_uart_variant_must_run_its_own_case(self):
        opened = "comms_uart_validation.open_result_is_stable"
        duplicate = "comms_uart_validation.duplicate_interface_name_is_rejected"

        def uart(scenario, case):
            return report("kfsw.comms." + scenario, root="comms_uart_validation", name=case)

        # Discovery lists both cases, even though each build links only one.
        peers = [uart("uart_open.success", opened), uart("uart_duplicate_name", duplicate)]
        for scenario, required, wrong in (("uart_open.codec_check", opened, duplicate),
                                          ("uart_duplicate_name.csp1", duplicate, opened)):
            with self.subTest(scenario=scenario):
                variant = uart(scenario, required)
                plan = combine(*peers, variant)
                self.check(*peers, variant, plan=plan)
                with self.assertRaisesRegex(ValueError, f"{scenario} {NATIVE64} {required}"):
                    self.check(*peers, uart(scenario, wrong), plan=plan)

    def check_pair(self, root, family, variants, required):
        def run(variant):
            return report(f"{family}.{variant}", root=root, name=required)

        first, second = variants
        plan = combine(run(first), run(second))
        self.check(run(first), run(second), plan=plan)
        for missing, peer in ((first, second), (second, first)):
            with self.subTest(variant=missing), self.assertRaisesRegex(
                    ValueError, f"{missing} {NATIVE64} {required}"):
                incomplete = run(missing)
                incomplete["testsuites"][0]["testcases"].pop()
                self.check(incomplete, run(peer), plan=plan)

    def test_broadcast_boundary_is_checked_for_each_csp_version(self):
        self.check_pair("services_fbo_schedule", "kfsw.services.fbo.schedule", ("csp1", "csp2"),
                        "fbo_schedule.only_unicast_destinations_can_be_scheduled")

    def test_slot_zero_check_runs_in_flight_and_golden(self):
        self.check_pair("services_fwu", "kfsw.services.fwu", ("mcuboot", "mcuboot_golden"),
                        "fwu_mcuboot.unconfirmed_primary_even_when_no_revert_is_reported")

    def test_each_planned_platform_needs_its_own_pass(self):
        with self.assertRaisesRegex(ValueError, "missing pass: .*native_sim/native command.once"):
            self.check(report(), report(name="command.extra", platform=NATIVE32),
                       plan=combine(report(), report(platform=NATIVE32)))

    def test_duplicate_suite_report_and_missing_part(self):
        for parts in ((report(), report()), ()):
            with self.subTest(parts=parts), self.assertRaises(ValueError):
                self.check(*parts, plan=report())

    def test_case_missing_even_when_suite_passed(self):
        with self.assertRaisesRegex(ValueError, "missing pass"):
            self.check(report(name="command.extra"), plan=report())

    def test_bad_identifier_or_empty_execution_fails(self):
        for cases in ([], [{"identifier": "wrong.test", "status": "passed"}],
                      [{"identifier": "base.", "status": "passed"}],
                      [{"identifier": "base.a", "status": "skipped"}],
                      [{"identifier": "base.a", "status": "passed"}] * 2):
            part = report()
            part["testsuites"][0]["testcases"] = cases
            with self.subTest(cases=cases), self.assertRaises(ValueError):
                self.check(part, plan=report())

    def test_failed_or_unknown_case_does_not_count(self):
        for status in ("failed", "error", "blocked", None):
            with self.subTest(status=status), self.assertRaisesRegex(ValueError, "unexpected"):
                self.check(report(status=status), report("another_variant"))

    def test_companions_are_scoped_to_the_same_revision(self):
        for root, name, key in (("services_boot_budget", "boot_budget.hosted_prepare", "boot"),
                                ("services_fwu", "services_fwu_restart.restart_is_idle_with_partial_image", "restart")):
            case = report(root=root, name=name, status="skipped")
            self.check(case)
            # A runtime skip can be absent from static test discovery.
            with self.subTest(unplanned=name), self.assertRaisesRegex(ValueError, "stale"):
                self.check(case, plan=report(root=root, name="other.planned"), **{key: OTHER})
            for stale in ("", OTHER):
                with self.subTest(key=key, revision=stale), self.assertRaisesRegex(ValueError, "stale"):
                    self.check(case, report("variant", root=root, name=name), **{key: stale})

    def test_scan_only_exceptions_are_scoped_to_source_and_width(self):
        for root, name, platform in (("services_param_persistence", "v1_2_3_writer.write_fixture", NATIVE64),
                                     ("platform_time", "platform_time.wallclock_absent", NATIVE32)):
            self.check(report(root=root, platform=platform), plan=report(root=root, name=name, platform=platform))
            with self.assertRaisesRegex(ValueError, "missing pass"):
                self.check(report(), plan=report(name=name))
            alternate = NATIVE32 if platform == NATIVE64 else NATIVE64
            with self.assertRaisesRegex(ValueError, "missing pass"):
                self.check(report(root=root, platform=alternate), plan=report(root=root, name=name, platform=alternate))

    def test_duplicate_case_names_in_different_trees_stay_distinct(self):
        module = report()
        module["testsuites"][0]["path"] = "/work/kfsw-modules/tests/services_command"
        with self.assertRaisesRegex(ValueError, "suites differ"):
            self.check(module, plan=report())

    def test_empty_plan_fails(self):
        with self.assertRaisesRegex(ValueError, "empty plan"):
            self.check(plan={"testsuites": []})


if __name__ == "__main__":
    unittest.main()
