"""Exercise the Pages workflow and report gates without compiling firmware."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import yaml


ROOT = Path(__file__).resolve().parents[2]


class Pages(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.workspace = Path(temp.name)
        self.repo = self.workspace / "k-fsw"
        self.env = {"PATH": f"{self.workspace}:{os.environ['PATH']}"}

    def copy(self, *files):
        for path in files:
            target = self.repo / path
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(ROOT / path, target)

    def script(self, path, body):
        path.write_text("#!/usr/bin/env bash\nset -eu\n" + body)
        path.chmod(0o755)

    def invoke(self, script, **env):
        return subprocess.run([self.repo / script], cwd=self.workspace, env={**self.env, **env},
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def test_develop_push_runs_the_full_software_workflow(self):
        workflow = yaml.safe_load((ROOT / ".github/workflows/ci.yml").read_text())
        self.assertEqual(set(workflow["on"]["push"]["branches"]), {"main", "develop"})
        self.assertIn("workflow_dispatch", workflow["on"])
        self.assertIn("pull_request", workflow["on"])
        for job in ("csp-v1", "analysis", "valgrind", "ubsan", "robot"):
            condition = " ".join(workflow["jobs"][job]["if"].split())
            self.assertEqual(condition, "github.event_name != 'pull_request' || "
                             "github.base_ref == 'develop' || github.base_ref == 'main'", job)

    def test_failed_twister_parts_upload_only_reports_and_logs(self):
        workflow = yaml.safe_load((ROOT / ".github/workflows/ci.yml").read_text())
        for job, directory in (("unit", "twister"), ("ubsan", "ubsan")):
            with self.subTest(job=job):
                steps = workflow["jobs"][job]["steps"]
                run = next(i for i, step in enumerate(steps)
                           if f"/ci/{job}.sh --subset" in step.get("run", ""))
                self.assertFalse(steps[run].get("continue-on-error"))
                name = directory + "-diagnostics-${{ matrix.part }}"
                upload = next(step for step in steps[run + 1:]
                              if step.get("with", {}).get("name") == name)
                self.assertTrue(upload["uses"].startswith("actions/upload-artifact@"))
                self.assertEqual(upload["if"], "failure()")
                self.assertEqual(upload["with"]["if-no-files-found"], "ignore")
                self.assertEqual(set(upload["with"]["path"].splitlines()), {
                    f"build/{directory}/{path}"
                    for path in ("twister.json", "testplan.json", "twister.log", "**/handler.log")
                })

    def test_only_main_can_publish(self):
        workflow = yaml.safe_load((ROOT / ".github/workflows/pages.yml").read_text())
        self.assertEqual(set(workflow["on"]["push"]["branches"]), {"main", "develop"})
        self.assertIn("workflow_dispatch", workflow["on"])
        self.assertIn("github.ref", workflow["concurrency"]["group"])
        self.assertEqual(workflow["concurrency"]["cancel-in-progress"],
                         "${{ github.ref == 'refs/heads/develop' }}")
        build, deploy = (workflow["jobs"][job] for job in ("build", "deploy"))
        self.assertEqual(build.get("permissions", workflow["permissions"]), {"contents": "read"})
        site = next(step for step in build["steps"] if step.get("run") == "./k-fsw/tools/docs/site.sh")
        self.assertEqual(site["env"]["KFSW_SITE_REF"], "${{ github.ref }}")
        steps = {step["uses"].split("@")[0]: step for step in build["steps"] if "uses" in step}
        setup = steps["./k-fsw/.github/actions/workspace"]["with"]
        self.assertEqual(setup["reuse-across-folders"], "false")
        self.assertIn("gcovr-diagnostics.log", steps["actions/upload-artifact"]["with"]["path"])
        main = "github.ref == 'refs/heads/main'"
        self.assertEqual(steps["actions/upload-pages-artifact"]["if"], main)
        self.assertEqual(deploy["if"], main)
        self.assertEqual(deploy["needs"], "build")
        self.assertEqual(deploy["permissions"]["pages"], "write")
        self.assertEqual(deploy["permissions"]["id-token"], "write")
        for action in ("actions/configure-pages", "actions/deploy-pages"):
            self.assertNotIn(action, steps)
            self.assertTrue(any(step.get("uses", "").startswith(action + "@") for step in deploy["steps"]))

    def test_reports_follow_the_checked_out_revision_or_fail(self):
        self.copy("tools/docs/site.sh", "docs/theme/kfsw-versions.js", "west.yml")
        # A detached checkout can have only the remote-tracking branch.
        self.script(self.workspace / "git", """
if [[ "$3" == rev-parse && "${6:-}" == refs/heads/* && -n "${REMOTE_ONLY:-}" ]]; then
    exit 1
fi
if [[ "$3 $4" == "worktree add" && "$7" == */k-fsw ]]; then
    mkdir -p "$7/tools/docs"
    cp "$2/west.yml" "$7"
    cp "$2/tools/docs/build.sh" "$7/tools/docs"
    echo "$8" > "$7/ref"
fi
""")
        self.script(self.repo / "tools/docs/build.sh", """
ref=$(cat "$(dirname "$0")/../../ref")
mkdir -p "$KFSW_OUTPUT_ROOT/docs/html"
if [[ "$ref" != HEAD || -z "${NO_INDEX:-}" ]]; then
    echo "$ref" > "$KFSW_OUTPUT_ROOT/docs/html/index.html"
fi
""")
        site = self.workspace / "build/docs/site"
        for branch, slug in (("main", "main"), ("develop", "develop"), ("feature/test", "preview")):
            with self.subTest(branch=branch):
                result = self.invoke("tools/docs/site.sh", KFSW_SITE_REF=f"refs/heads/{branch}")
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertEqual(json.loads((site / "versions.json").read_text())["default"], slug)
                self.assertEqual((site / slug / "index.html").read_text().strip(), "HEAD")
        result = self.invoke("tools/docs/site.sh", KFSW_SITE_REF="refs/heads/main", REMOTE_ONLY="1")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("refs/remotes/origin/develop", (site / "develop/index.html").read_text())
        result = self.invoke("tools/docs/site.sh", KFSW_SITE_REF="refs/heads/main", NO_INDEX="1")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("could not build main", result.stdout)
        self.assertFalse((site / "versions.json").exists())

    @unittest.skipUnless(all(shutil.which(name) for name in ("gcc", "gcov", "gcovr")),
                         "requires GCC and gcovr")
    def test_only_external_objects_can_have_unreadable_counters(self):
        shutil.copy(ROOT / "config/gcovr.cfg", self.workspace / "gcovr.cfg")
        src = self.repo / "app/main.c"
        src.parent.mkdir(parents=True)
        src.write_text("int main(void) { return 0; }\n")
        objects = self.workspace / "build/CMakeFiles/app.dir"
        external = self.workspace / "build/zephyr/CMakeFiles/zephyr.dir/lib/heap"
        objects.mkdir(parents=True)
        external.mkdir(parents=True)
        subprocess.run(["gcc", "--coverage", "-c", src, "-o", "main.o"], cwd=objects, check=True)
        subprocess.run(["gcc", "--coverage", "main.o", "-o", "run"], cwd=objects, check=True)
        subprocess.run([objects / "run"], cwd=objects, check=True)
        shutil.copy(objects / "main.gcno", external / "heap.gcno")
        (external / "heap.gcda").touch()
        command = ["gcovr", "-r", ".", "--json-summary", "summary.json", "build"]
        result = subprocess.run(command, cwd=self.workspace, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        summary = json.loads((self.workspace / "summary.json").read_text())
        self.assertEqual(summary["line_covered"], 1)
        (objects / "main.gcda").write_bytes(b"")
        result = subprocess.run(command, cwd=self.workspace, capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("main.gcda", result.stderr)

    def coverage_fixture(self):
        self.copy("tools/ci/coverage.sh", "config/gcovr.cfg", "config/coverage-floors.json")
        (self.repo / "tools/_common.sh").write_text('export KFSW_ROOT="$(dirname "$KFSW_REPO_DIR")"\n')
        for name in ("gcovr", "gcov"):
            self.script(self.workspace / name, f"echo {name} fixture\n")
        self.env.update(CCACHE_BASEDIR=str(self.workspace), CCACHE_NOHASHDIR="1")
        self.script(self.repo / "tools/ci/unit.sh", """
[[ ! -v CCACHE_BASEDIR && ! -v CCACHE_NOHASHDIR ]]
cp -r "$KFSW_ROOT/reports" "$KFSW_TWISTER_OUT_DIR"
exit "${STATUS:-0}"
""")
        reports = self.workspace / "reports"
        reports.mkdir()
        return reports

    def test_collection_error_retains_bounded_diagnostics(self):
        reports = self.coverage_fixture()
        (reports / "coverage.log").write_text("x" * 150000 + "\n(ERROR) cannot open source\n")
        result = self.invoke("tools/ci/coverage.sh", STATUS="64")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("cannot open source", result.stdout)
        diagnostics = (self.workspace / "build/coverage/gcovr-diagnostics.log").read_text()
        self.assertLess(len(diagnostics), 66000)
        self.assertIn("gcovr fixture", diagnostics)
        self.assertIn("cannot open source", diagnostics)

    def test_isolated_coverage_does_not_replace_another_runs_reports(self):
        reports = self.coverage_fixture()
        (reports / "coverage.log").write_text("collection error")
        previous = self.workspace / "build/coverage/html/index.html"
        previous.parent.mkdir(parents=True)
        previous.write_text("previous report")
        target = self.workspace / "another run"
        result = self.invoke("tools/ci/coverage.sh", KFSW_OUTPUT_ROOT=str(target), STATUS="64")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("collection error", (target / "coverage/gcovr-diagnostics.log").read_text())
        self.assertEqual(previous.read_text(), "previous report")

    def complete_coverage_fixture(self):
        reports = self.coverage_fixture()
        (reports / "coverage").mkdir()
        for name in ("index.html", "coverage.xml", "coverage.txt"):
            (reports / "coverage" / name).write_text("report")
        summary = {f"{kind}_{field}": value for kind in ("line", "branch", "function")
                   for field, value in (("covered", 1), ("total", 1), ("percent", 100.0))}
        (reports / "coverage_summary.json").write_text(json.dumps(summary))
        floors = json.loads((self.repo / "config/coverage-floors.json").read_text())
        names = [*floors["files"], "kfsw-platform/src/boot_choice.c",
                 "k-fsw/app/src/main.c", "kfsw-comms/src/can.c",
                 "kfsw-modules/button-test/src/button_test.c"]
        files = [{"file": name, "lines": [{"count": 1, "branches": [{"count": 1}]}]}
                 for name in names]
        return reports, files

    def test_full_coverage_requires_hits_in_each_source_tree(self):
        reports, files = self.complete_coverage_fixture()
        # All boot and recovery floors still pass. An absent tree, a zero count
        # and a hit on an excluded line must each prevent publication.
        files = [entry for entry in files if not entry["file"].startswith("k-fsw/app/")]
        for entry in files:
            if entry["file"].startswith("kfsw-comms/src/"):
                entry["lines"][0]["count"] = 0
            if entry["file"].startswith("kfsw-modules/"):
                entry["lines"][0]["gcovr/excluded"] = True
        (reports / "coverage.json").write_text(json.dumps({"files": files}))
        result = self.invoke("tools/ci/coverage.sh")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        for prefix in ("k-fsw/app/", "kfsw-comms/src/", "kfsw-modules/"):
            self.assertIn(f"{prefix}: no covered lines", result.stdout)
        self.assertFalse((self.workspace / "build/coverage/html/index.html").exists())

    def test_only_complete_reports_above_the_floors_pass(self):
        reports, files = self.complete_coverage_fixture()
        (reports / "coverage.json").write_text(json.dumps({"files": files}))
        result = self.invoke("tools/ci/coverage.sh")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertTrue((self.workspace / "build/coverage/html/index.html").exists())
        files[0]["lines"][0]["count"] = 0
        (reports / "coverage.json").write_text(json.dumps({"files": files}))
        result = self.invoke("tools/ci/coverage.sh")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("lines 0.0% below the", result.stdout)
        self.assertFalse((self.workspace / "build/coverage/html/index.html").exists())
        (reports / "coverage/index.html").write_text("")
        result = self.invoke("tools/ci/coverage.sh")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing or empty coverage/index.html", result.stdout)


if __name__ == "__main__":
    unittest.main()
