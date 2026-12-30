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

    def test_only_complete_reports_above_the_floors_pass(self):
        reports = self.coverage_fixture()
        (reports / "coverage").mkdir()
        for name in ("index.html", "coverage.xml", "coverage.txt"):
            (reports / "coverage" / name).write_text("report")
        summary = {f"{kind}_{field}": value for kind in ("line", "branch", "function")
                   for field, value in (("covered", 1), ("total", 1), ("percent", 100.0))}
        (reports / "coverage_summary.json").write_text(json.dumps(summary))
        floors = json.loads((self.repo / "config/coverage-floors.json").read_text())
        line = {"count": 1, "branches": [{"count": 1}]}
        files = [{"file": name, "lines": [line]} for name in floors["files"]]
        (reports / "coverage.json").write_text(json.dumps({"files": files}))
        result = self.invoke("tools/ci/coverage.sh")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertTrue((self.workspace / "build/coverage/html/index.html").exists())
        line["count"] = 0
        (reports / "coverage.json").write_text(json.dumps({"files": files}))
        result = self.invoke("tools/ci/coverage.sh")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("below the", result.stdout)
        self.assertFalse((self.workspace / "build/coverage/html/index.html").exists())
        (reports / "coverage/index.html").write_text("")
        result = self.invoke("tools/ci/coverage.sh")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing or empty coverage/index.html", result.stdout)


if __name__ == "__main__":
    unittest.main()
