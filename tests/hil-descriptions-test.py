#!/usr/bin/env python3
# Adapted from dgonzalez97/robot-terminal-runner, tests/test_test_descriptions.py
# commit 3ce5f98fc3e0b1216b97470c175b5f30391a5b8d; MIT, see
# tools/hil/LICENSE.robot-terminal-runner. Extended for K-FSW catalog checks.
"""Unit tests for YAML test descriptions.

These tests run offline. They do not start tmux or talk to hardware.
"""

import io
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from xml.etree import ElementTree

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.hil.test_descriptions import (  # noqa: E402
    DescriptionError,
    DescriptionModifier,
    load_descriptions,
    main,
)


VALID_ITEM = """\
  - id: demo.id
    suite: Boot
    test: NUCLEO Reports Boot And Ready
    purpose: Proves the pane contains the expected line.
    tags: [smoke]
    requirements: []
    hardware: ["none"]
    duration_s: null
    destructive: false
    preconditions: []
    evidence: ["a log line"]
"""


def _write(directory, name, text):
    path = os.path.join(directory, name)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)
    return path


class LoadDescriptionsTest(unittest.TestCase):
    def test_mapping_catalog_returns_one_normalized_entry(self):
        # Breaks if a `tests:` catalog is dropped, mistyped, or not normalized.
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", "tests:\n" + VALID_ITEM)
            loaded = load_descriptions(path)
        self.assertEqual(
            loaded,
            [
                {
                    "id": "demo.id",
                    "suite": "Boot",
                    "test": "NUCLEO Reports Boot And Ready",
                    "purpose": "Proves the pane contains the expected line.",
                    "tags": ["smoke"],
                    "requirements": [],
                    "hardware": ["none"],
                    "duration_s": None,
                    "destructive": False,
                    "preconditions": [],
                    "evidence": ["a log line"],
                }
            ],
        )

    def test_bare_list_is_accepted(self):
        # Breaks if a one-suite file (a bare list) is rejected.
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "suite.yaml", VALID_ITEM)
            loaded = load_descriptions(path)
        self.assertEqual(loaded[0]["id"], "demo.id")
        self.assertEqual(loaded[0]["duration_s"], None)

    def test_unknown_key_names_file_and_test(self):
        text = "tests:\n" + VALID_ITEM.replace(
            'evidence: ["a log line"]',
            'evidence: ["a log line"]\n    owner: someone',
        )
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", text)
            with self.assertRaises(DescriptionError) as caught:
                load_descriptions(path)
        message = str(caught.exception)
        self.assertIn(path, message)
        self.assertIn("demo.id", message)
        self.assertIn("unknown keys: owner", message)

    def test_missing_required_key_names_file_and_item(self):
        text = "tests:\n" + "\n".join(
            line
            for line in VALID_ITEM.splitlines()
            if not line.startswith("    purpose:")
        )
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", text + "\n")
            with self.assertRaises(DescriptionError) as caught:
                load_descriptions(path)
        message = str(caught.exception)
        self.assertIn(path, message)
        self.assertIn("demo.id", message)
        self.assertIn("missing required keys: purpose", message)

    def test_wrong_types_are_rejected(self):
        # Each case is a value the loader must not coerce into the field.
        cases = [
            (
                "tags: [smoke]",
                "tags: smoke",
                "tags: expected a list of non-empty strings",
            ),
            (
                "tags: [smoke]",
                "tags: [1]",
                "tags: expected a list of non-empty strings",
            ),
            (
                "duration_s: null",
                "duration_s: true",
                "duration_s: expected a non-negative number or null",
            ),
            (
                "duration_s: null",
                "duration_s: -1",
                "duration_s: expected a non-negative number or null",
            ),
            (
                "duration_s: null",
                'duration_s: "10"',
                "duration_s: expected a non-negative number or null",
            ),
            (
                "destructive: false",
                'destructive: "false"',
                "destructive: expected a bool",
            ),
            (
                "purpose: Proves the pane contains the expected line.",
                'purpose: ""',
                "purpose: expected a non-empty string",
            ),
            (
                'hardware: ["none"]',
                'hardware: [""]',
                "hardware: expected a list of non-empty strings",
            ),
        ]
        for old, new, expected in cases:
            text = "tests:\n" + VALID_ITEM.replace(old, new)
            with tempfile.TemporaryDirectory() as directory:
                path = _write(directory, "catalog.yaml", text)
                with self.assertRaises(DescriptionError) as caught:
                    load_descriptions(path)
            message = str(caught.exception)
            self.assertIn(path, message, message)
            self.assertIn("demo.id", message, message)
            self.assertIn(expected, message, message)

    def test_null_duration_and_numbers_are_kept(self):
        text = """\
tests:
  - id: a.zero
    suite: Boot
    test: Zero
    purpose: Takes no measured time.
    tags: []
    requirements: []
    hardware: []
    duration_s: 0
    destructive: false
    preconditions: []
    evidence: []
  - id: a.fraction
    suite: Boot
    test: Fraction
    purpose: Takes a second and a half.
    tags: []
    requirements: []
    hardware: []
    duration_s: 1.5
    destructive: false
    preconditions: []
    evidence: []
"""
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", text)
            loaded = load_descriptions(path)
        self.assertEqual(loaded[0]["duration_s"], 0)
        self.assertEqual(loaded[1]["duration_s"], 1.5)
        self.assertEqual(loaded[0]["hardware"], [])

    def test_duplicate_ids_are_rejected(self):
        text = (
            "tests:\n"
            + VALID_ITEM
            + VALID_ITEM.replace(
                "test: NUCLEO Reports Boot And Ready",
                "test: Another Test",
            )
        )
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", text)
            with self.assertRaises(DescriptionError) as caught:
                load_descriptions(path)
        message = str(caught.exception)
        self.assertIn(path, message)
        self.assertIn("duplicate id 'demo.id'", message)

    def test_duplicate_suite_and_test_are_rejected(self):
        text = (
            "tests:\n"
            + VALID_ITEM
            + VALID_ITEM.replace("id: demo.id", "id: demo.other")
        )
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", text)
            with self.assertRaises(DescriptionError) as caught:
                load_descriptions(path)
        message = str(caught.exception)
        self.assertIn(path, message)
        self.assertIn("demo.other", message)
        self.assertIn("duplicate test 'Boot :: NUCLEO Reports Boot And Ready'", message)

    def test_duplicate_yaml_key_names_file_and_line(self):
        text = "tests:\n" + VALID_ITEM.replace(
            "    suite: Boot\n",
            "    suite: Boot\n    suite: Other\n",
        )
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", text)
            with self.assertRaises(DescriptionError) as caught:
                load_descriptions(path)
        message = str(caught.exception)
        self.assertIn(path, message)
        self.assertIn("duplicate key 'suite'", message)

    def test_invalid_yaml_names_the_file(self):
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", "tests: [\n")
            with self.assertRaises(DescriptionError) as caught:
                load_descriptions(path)
        self.assertIn(path, str(caught.exception))
        self.assertIn("invalid YAML", str(caught.exception))

    def test_missing_file_names_the_path(self):
        path = os.path.join(tempfile.gettempdir(), "no-such-catalog.yaml")
        with self.assertRaises(DescriptionError) as caught:
            load_descriptions(path)
        message = str(caught.exception)
        self.assertIn(path, message)
        self.assertIn("cannot read catalog", message)

    def test_empty_file_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", "")
            with self.assertRaises(DescriptionError) as caught:
                load_descriptions(path)
        self.assertIn("catalog is empty", str(caught.exception))

    def test_top_level_shape_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", "owner: someone\ntests: []\n")
            with self.assertRaises(DescriptionError) as caught:
                load_descriptions(path)
        self.assertIn("unknown keys: owner", str(caught.exception))


class ModifierTest(unittest.TestCase):
    def _catalog(self, directory):
        text = """\
tests:
  - id: boot.alpha
    suite: Boot
    test: Alpha
    purpose: Proves the pane contains the expected line.
    tags: [hil]
    requirements: [REQ-1]
    hardware: ["none"]
    duration_s: 10
    destructive: false
    preconditions: ["tmux is installed"]
    evidence: ["tests/tmux_output.log"]
  - id: boot.beta
    suite: Boot
    test: Beta
    purpose: Resets the board and checks the counter.
    tags: [board]
    requirements: []
    hardware: [nucleo]
    duration_s: null
    destructive: true
    preconditions: []
    evidence: ["reset log"]
  - id: can.alpha
    suite: Can
    test: Alpha
    purpose: Talks to a different suite that reuses the test name.
    tags: [can]
    requirements: []
    hardware: [can-adapter]
    duration_s: 1.5
    destructive: false
    preconditions: []
    evidence: []
"""
        return _write(directory, "catalog.yaml", text)

    def _suite(self):
        from robot.api import TestSuite

        root = TestSuite(name="Root")
        boot = root.suites.create(name="Boot")
        boot.tests.create(name="Alpha", doc="original", tags=["keep"])
        boot.tests.create(name="Gamma", doc="leave me", tags=["old"])
        beta = boot.tests.create(name="Beta", doc="original beta", tags=["keep"])
        can = root.suites.create(name="Can")
        can.tests.create(name="Alpha", doc="can original", tags=["wire"])
        return root, boot, can, beta

    def test_modifier_replaces_documentation_and_adds_tags(self):
        # Breaks if documentation is appended, replaced with only the purpose,
        # or if existing tags are dropped.
        with tempfile.TemporaryDirectory() as directory:
            modifier = DescriptionModifier(self._catalog(directory))
            root, boot, _can, _beta = self._suite()
            root.visit(modifier)
        alpha = boot.tests[0]
        self.assertEqual(
            alpha.doc,
            "\n".join(
                [
                    "boot.alpha",
                    "",
                    "Proves the pane contains the expected line.",
                    "",
                    "Requirements: REQ-1",
                    "Hardware: none",
                    "Duration: 10s",
                    "Destructive: no",
                    "Preconditions:",
                    "- tmux is installed",
                    "Evidence:",
                    "- tests/tmux_output.log",
                ]
            ),
        )
        self.assertEqual(set(alpha.tags), {"keep", "hil"})

    def test_destructive_tag_follows_the_flag(self):
        with tempfile.TemporaryDirectory() as directory:
            modifier = DescriptionModifier(self._catalog(directory))
            root, boot, _can, beta = self._suite()
            root.visit(modifier)
        self.assertEqual(set(beta.tags), {"keep", "board", "destructive"})
        self.assertIn("Destructive: yes", beta.doc)
        self.assertIn("Duration: unknown", beta.doc)
        alpha = boot.tests[0]
        self.assertNotIn("destructive", set(alpha.tags))

    def test_other_suite_and_unknown_test_stay_unchanged(self):
        # Breaks if matching uses the test name alone, or the root suite name.
        with tempfile.TemporaryDirectory() as directory:
            modifier = DescriptionModifier(self._catalog(directory))
            root, boot, can, _beta = self._suite()
            root.visit(modifier)
        self.assertEqual(boot.tests[1].doc, "leave me")
        self.assertEqual(set(boot.tests[1].tags), {"old"})
        self.assertEqual(
            can.tests[0].doc,
            "\n".join(
                [
                    "can.alpha",
                    "",
                    "Talks to a different suite that reuses the test name.",
                    "",
                    "Requirements: none",
                    "Hardware: can-adapter",
                    "Duration: 1.5s",
                    "Destructive: no",
                    "Preconditions:",
                    "- none",
                    "Evidence:",
                    "- none",
                ]
            ),
        )
        self.assertEqual(set(can.tests[0].tags), {"wire", "can"})


class CheckCommandTest(unittest.TestCase):
    def test_directory_matches_child_suite_name(self):
        # Breaks if the folder name is used instead of the file's suite name.
        robot = "*** Test Cases ***\nNUCLEO Reports Boot And Ready\n    No Operation\n"
        catalog = "tests:\n" + VALID_ITEM
        with tempfile.TemporaryDirectory() as directory:
            suite_dir = os.path.join(directory, "suites")
            os.makedirs(suite_dir)
            _write(suite_dir, "boot.robot", robot)
            path = _write(directory, "catalog.yaml", catalog)
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                code = main(["check", path, suite_dir])
        self.assertEqual(code, 0, stdout.getvalue())
        self.assertEqual(stdout.getvalue(), "ok\n")

    def test_lists_missing_and_stale_entries(self):
        robot = (
            "*** Test Cases ***\n"
            "Only In Robot\n"
            "    No Operation\n"
            "Shared\n"
            "    No Operation\n"
        )
        catalog = """\
tests:
  - id: boot.shared
    suite: Boot
    test: Shared
    purpose: Still in the suite.
    tags: []
    requirements: []
    hardware: ["none"]
    duration_s: null
    destructive: false
    preconditions: []
    evidence: []
  - id: boot.gone
    suite: Boot
    test: Only In Catalog
    purpose: Removed from the suite.
    tags: []
    requirements: []
    hardware: ["none"]
    duration_s: null
    destructive: false
    preconditions: []
    evidence: []
"""
        with tempfile.TemporaryDirectory() as directory:
            robot_path = _write(directory, "boot.robot", robot)
            path = _write(directory, "catalog.yaml", catalog)
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                code = main(["check", path, robot_path])
        self.assertEqual(code, 1)
        self.assertEqual(
            stdout.getvalue(),
            "tests with no description:\n"
            "- Boot :: Only In Robot\n"
            "descriptions whose test no longer exists:\n"
            "- boot.gone: Boot :: Only In Catalog\n",
        )

    def test_invalid_catalog_exits_nonzero(self):
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", "tests: {}\n")
            stderr = io.StringIO()
            with redirect_stderr(stderr):
                code = main(["check", path, "unused.robot"])
        self.assertEqual(code, 1)
        self.assertIn(path, stderr.getvalue())
        self.assertIn("tests: expected a list of test mappings", stderr.getvalue())

    def test_missing_robot_file_exits_nonzero(self):
        with tempfile.TemporaryDirectory() as directory:
            path = _write(directory, "catalog.yaml", "tests: []\n")
            missing = os.path.join(directory, "missing.robot")
            stderr = io.StringIO()
            with redirect_stderr(stderr):
                code = main(["check", path, missing])
        self.assertEqual(code, 1)
        self.assertIn(missing, stderr.getvalue())

    def test_module_check_command(self):
        # Breaks if `python tools/hil/test_descriptions.py check` stops working.
        robot = "*** Test Cases ***\nAlpha\n    No Operation\n"
        catalog = """\
tests:
  - id: boot.alpha
    suite: Boot
    test: Alpha
    purpose: Covers the module entry point.
    tags: []
    requirements: []
    hardware: ["none"]
    duration_s: null
    destructive: false
    preconditions: []
    evidence: []
"""
        with tempfile.TemporaryDirectory() as directory:
            robot_path = _write(directory, "boot.robot", robot)
            path = _write(directory, "catalog.yaml", catalog)
            proc = subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "tools/hil/test_descriptions.py"),
                    "check",
                    path,
                    robot_path,
                ],
                cwd=str(ROOT),
                capture_output=True,
                text=True,
            )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stdout, "ok\n")

    def test_prerunmodifier_cli_sets_doc_and_tags(self):
        # Breaks if Robot Framework cannot load the file path as a modifier.
        robot = (
            "*** Test Cases ***\n"
            "Alpha Case Runs\n"
            "    [Documentation]    original\n"
            "    [Tags]    keep\n"
            "    No Operation\n"
        )
        catalog = """\
tests:
  - id: alpha.runs
    suite: Alpha Case
    test: Alpha Case Runs
    purpose: Applied through the pre-run modifier.
    tags: [hil]
    requirements: []
    hardware: ["none"]
    duration_s: 10
    destructive: true
    preconditions: []
    evidence: ["output.xml"]
"""
        with tempfile.TemporaryDirectory() as directory:
            robot_path = _write(directory, "alpha_case.robot", robot)
            catalog_path = _write(directory, "catalog.yaml", catalog)
            output = os.path.join(directory, "output.xml")
            proc = subprocess.run(
                [
                    sys.executable,
                    "-m",
                    "robot",
                    "--prerunmodifier",
                    str(ROOT / "tools/hil/test_descriptions.py") + ":" + catalog_path,
                    "--dryrun",
                    "--output",
                    output,
                    "--log",
                    "NONE",
                    "--report",
                    "NONE",
                    "--console",
                    "quiet",
                    robot_path,
                ],
                cwd=str(ROOT),
                capture_output=True,
                text=True,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            tree = ElementTree.parse(output)
        doc = tree.find(".//test/doc")
        tags = [element.text for element in tree.findall(".//test/tag")]
        self.assertIsNotNone(doc)
        self.assertIn("Applied through the pre-run modifier.", doc.text)
        self.assertIn("Duration: 10s", doc.text)
        self.assertIn("Destructive: yes", doc.text)
        self.assertIn("keep", tags)
        self.assertIn("hil", tags)
        self.assertIn("destructive", tags)


class ShippedCatalogTest(unittest.TestCase):
    def test_catalog_matches_repository(self):
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            code = main(
                [
                    "check",
                    str(ROOT / "tests/hil/catalog.yaml"),
                    str(ROOT / "tests/hil"),
                    "--repo-root",
                    str(ROOT),
                ]
            )
        self.assertEqual(code, 0, stdout.getvalue())
        self.assertEqual(stdout.getvalue(), "ok\n")

    def test_kfsw_catalog_loads(self):
        # The catalog includes Robot cases and standalone bench entry points.
        loaded = load_descriptions(ROOT / "tests/hil/catalog.yaml")
        ids = [item["id"] for item in loaded]
        self.assertEqual(len(ids), len(set(ids)))
        self.assertGreater(len(loaded), 0)


class ProjectCatalogTest(unittest.TestCase):
    def setUp(self):
        import yaml
        from tools.hil import test_descriptions

        self.yaml = yaml
        self.module = test_descriptions
        self.work = tempfile.TemporaryDirectory()
        self.addCleanup(self.work.cleanup)
        self.root = Path(self.work.name)
        self.hil = self.root / "tests/hil"
        self.hil.mkdir(parents=True)
        self.robot = self.hil / "boot.robot"
        self.robot.write_text(
            "*** Test Cases ***\nNUCLEO Reports Boot And Ready\n    No Operation\n"
        )
        self.catalog = self.hil / "catalog.yaml"
        self.item = yaml.safe_load(VALID_ITEM)[0]
        self.script = dict(
            self.item, id="script.demo", kind="script", path="tests/hil/demo.sh"
        )
        del self.script["suite"], self.script["test"]
        (self.hil / "demo.sh").write_text("#!/bin/sh\nexit 0\n")
        for name in test_descriptions.REQUIREMENT_MANIFESTS:
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('{"requirements": []}')

    def write(self, *items):
        self.catalog.write_text(self.yaml.safe_dump({"tests": list(items)}))

    def check(self):
        return self.module.run_check(self.catalog, [str(self.hil)], repo_root=self.root)

    def manifest(self, name, data):
        import json

        (self.root / name).parent.mkdir(parents=True, exist_ok=True)
        (self.root / name).write_text(json.dumps(data))

    def test_mixed_catalog_and_legacy_normalization(self):
        self.write(self.item, self.script)
        self.assertEqual(self.check(), ("ok\n", 0))
        self.assertEqual(load_descriptions(self.catalog)[0], self.item)
        self.write(dict(self.item, kind="robot"), self.script)
        self.assertEqual(load_descriptions(self.catalog)[0], self.item)
        suite = self.module.TestSuite.from_file_system(str(self.hil))
        suite.visit(DescriptionModifier(self.catalog))
        self.assertIn("demo.id", suite.suites[0].tests[0].doc)

    def test_script_requires_repository_root(self):
        self.write(self.item, self.script)
        with self.assertRaisesRegex(DescriptionError, "requires --repo-root"):
            self.module.run_check(self.catalog, [str(self.hil)])

    def test_missing_and_stale_scripts(self):
        self.write(self.item)
        report, code = self.check()
        self.assertEqual(code, 1)
        self.assertIn("script with no description: tests/hil/demo.sh", report)
        self.write(self.item, self.script)
        (self.hil / "demo.sh").unlink()
        with self.assertRaisesRegex(
            DescriptionError, "missing repository file.*demo.sh"
        ):
            self.check()

    def test_discovers_python_and_shell_in_both_roots(self):
        self.write(self.item, self.script)
        for directory in (self.hil, self.root / "testbench/new"):
            directory.mkdir(parents=True, exist_ok=True)
            for name in ("new.sh", "new.py"):
                path = directory / name
                path.touch()
                report, code = self.check()
                self.assertEqual(code, 1)
                self.assertIn(path.relative_to(self.root).as_posix(), report)
                path.unlink()
        for name in self.module.SCRIPT_EXCLUSIONS:
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        self.assertEqual(self.check(), ("ok\n", 0))

    def test_duplicate_paths_and_malformed_identities(self):
        bad = [
            dict(self.script, suite="Boot"),
            dict(self.script, test="Bad"),
            dict(self.item, path="tests/hil/demo.sh"),
            dict(self.item, kind="unknown"),
        ]
        for entry in bad:
            with self.subTest(entry=entry):
                self.write(entry)
                with self.assertRaises(DescriptionError):
                    load_descriptions(self.catalog)
        self.write(self.script, dict(self.script, id="another"))
        with self.assertRaisesRegex(DescriptionError, "duplicate test"):
            load_descriptions(self.catalog)
        self.write(self.item, dict(self.script, id=self.item["id"]))
        with self.assertRaisesRegex(DescriptionError, "duplicate id"):
            load_descriptions(self.catalog)

    def test_noncanonical_script_paths(self):
        for path in (
            "/tmp/test.sh",
            "../test.sh",
            "tests/../test.sh",
            "./test.sh",
            "tests//test.sh",
            "tests/./test.sh",
            "tests/test.sh/",
            "tests\\test.sh",
            " tests/test.sh",
            ".",
        ):
            with self.subTest(path=path):
                self.write(dict(self.script, path=path))
                with self.assertRaises(DescriptionError):
                    load_descriptions(self.catalog)

    def test_external_symlinks_fail_even_when_undescribed(self):
        with tempfile.TemporaryDirectory() as external:
            target = Path(external) / "external.sh"
            target.touch()
            (self.hil / "external.sh").symlink_to(target)
            self.write(self.item, self.script)
            with self.assertRaisesRegex(DescriptionError, "external repository path"):
                self.check()

    def test_script_outside_declared_inventory(self):
        (self.root / "other.sh").touch()
        self.write(
            self.item, self.script, dict(self.script, id="outside", path="other.sh")
        )
        report, code = self.check()
        self.assertEqual(code, 1)
        self.assertIn("outside declared inventory", report)

    def test_unknown_requirements_and_missing_links(self):
        self.write(dict(self.item, requirements=["missing"]), self.script)
        report, code = self.check()
        self.assertEqual(code, 1)
        self.assertIn("unknown requirement: missing", report)
        self.manifest(
            "tests/requirements/software.json",
            {
                "required": [
                    {
                        "id": "startup",
                        "source": "tests/hil/boot.robot",
                        "suite": ["Hil", "Boot"],
                        "test": self.item["test"],
                    }
                ]
            },
        )
        self.write(self.item, self.script)
        report, code = self.check()
        self.assertEqual(code, 1)
        self.assertIn("catalog link missing", report)
        self.write(dict(self.item, requirements=["startup"]), self.script)
        self.assertEqual(self.check(), ("ok\n", 0))

    def test_known_but_unbacked_requirements_are_rejected(self):
        self.manifest(
            "tests/requirements/boot-update/requirements.json",
            {"requirements": [{"id": "KFSW-BOOT-001",
                               "verification": [{"test": "none"}]}]},
        )
        for entry in (self.item, self.script):
            with self.subTest(kind=entry.get("kind", "robot")):
                claimed = dict(entry, requirements=["KFSW-BOOT-001"])
                self.write(
                    claimed if entry is self.item else self.item,
                    claimed if entry is self.script else self.script,
                )
                report, code = self.check()
                self.assertEqual(code, 1)
                self.assertIn("unbacked requirement: KFSW-BOOT-001", report)

    def test_robot_link_cannot_be_claimed_by_another_entry(self):
        self.manifest(
            "tests/requirements/software.json",
            {"required": [{"id": "startup", "source": "tests/hil/boot.robot",
                           "suite": ["Hil", "Boot"], "test": self.item["test"]}]},
        )
        self.robot.write_text(self.robot.read_text() + "Other\n    No Operation\n")
        self.write(
            dict(self.item, requirements=["startup"]), self.script,
            dict(self.item, id="other", test="Other", requirements=["startup"]),
        )
        report, code = self.check()
        self.assertEqual(code, 1)
        self.assertIn("other: unbacked requirement: startup", report)

    def test_manifest_backed_script_requirement_is_accepted(self):
        self.manifest(
            "tests/requirements/boot-update/requirements.json",
            {"requirements": [{"id": "script-link",
                               "verification": [{"test": self.script["path"]}]}]},
        )
        self.write(self.item, dict(self.script, requirements=["script-link"]))
        self.assertEqual(self.check(), ("ok\n", 0))

    def test_manifest_script_requirement_missing_from_catalog_is_rejected(self):
        self.manifest(
            "tests/requirements/boot-update/requirements.json",
            {"requirements": [{"id": "script-link",
                               "verification": [{"test": self.script["path"]}]}]},
        )
        self.write(self.item, self.script)
        report, code = self.check()
        self.assertEqual(code, 1)
        self.assertIn("script-link: catalog link missing: tests/hil/demo.sh", report)

    def test_standalone_hk_smoke_requires_description(self):
        (self.root / "tests/hk-smoke.sh").touch()
        self.write(self.item, self.script)
        report, code = self.check()
        self.assertEqual(code, 1)
        self.assertIn("script with no description: tests/hk-smoke.sh", report)

    def test_selection_suite_hierarchy_must_match(self):
        self.write(dict(self.item, requirements=["startup"]), self.script)
        self.manifest(
            "tests/requirements/software.json",
            {
                "required": [
                    {
                        "id": "startup",
                        "source": "tests/hil/boot.robot",
                        "suite": ["Wrong", "Boot"],
                        "test": self.item["test"],
                    }
                ]
            },
        )
        report, code = self.check()
        self.assertEqual(code, 1)
        self.assertIn("missing or mismatched Robot selector", report)

    def test_legacy_check_also_rejects_ambiguous_names(self):
        other = self.hil / "other"
        other.mkdir()
        (other / "boot.robot").write_text(self.robot.read_text())
        self.write(self.item)
        with self.assertRaisesRegex(DescriptionError, "ambiguous Robot identity"):
            self.module.run_check(self.catalog, [str(self.hil)])

    def test_malformed_yaml_keys_are_reported(self):
        for key in ("[invalid]", "{invalid: key}"):
            self.catalog.write_text(f"{key}: value")
            stderr = io.StringIO()
            with redirect_stderr(stderr):
                code = main(["check", str(self.catalog), str(self.hil)])
            self.assertEqual(code, 1)
            self.assertIn("mapping keys must be strings", stderr.getvalue())

    def test_cli_argument_errors_return_two(self):
        for args in (
            ["check"],
            ["check", str(self.catalog)],
            ["check", str(self.catalog), str(self.hil), "--repo-root"],
        ):
            with self.subTest(args=args), redirect_stderr(io.StringIO()):
                self.assertEqual(main(args), 2)

    def test_flowdown_links_and_none_gaps(self):
        verification = {
            "kind": "physical",
            "test": "tests/hil/boot.robot",
            "suite": "Boot",
            "case": self.item["test"],
        }
        record = {
            "id": "KFSW-BOOT-003",
            "verification": [verification, {"test": "none"}],
        }
        self.manifest(
            "tests/requirements/boot-update/requirements.json",
            {"requirements": [record]},
        )
        self.write(self.item, self.script)
        self.assertIn("catalog link missing", self.check()[0])
        self.write(dict(self.item, requirements=[record["id"]]), self.script)
        self.assertEqual(self.check(), ("ok\n", 0))
        for key, value in (
            ("case", "Wrong case"),
            ("suite", "Wrong suite"),
            ("test", "tests/hil/other.robot"),
        ):
            with self.subTest(key=key):
                (self.hil / "other.robot").write_text(
                    "*** Settings ***\nDocumentation    Other\n"
                )
                record["verification"] = [dict(verification, **{key: value})]
                self.manifest(
                    "tests/requirements/boot-update/requirements.json",
                    {"requirements": [record]},
                )
                report, code = self.check()
                self.assertEqual(code, 1)
                self.assertIn("missing or mismatched Robot selector", report)

    def test_ambiguous_suite_names_are_rejected(self):
        other = self.hil / "other"
        other.mkdir()
        (other / "boot.robot").write_text(self.robot.read_text())
        self.write(self.item, self.script)
        with self.assertRaisesRegex(DescriptionError, "ambiguous Robot identity"):
            self.check()

    def test_script_never_matches_robot(self):
        self.write(self.script)
        suite = self.module.TestSuite.from_file_system(str(self.hil))
        test = suite.suites[0].tests[0]
        test.doc = "kept"
        suite.visit(DescriptionModifier(self.catalog))
        self.assertEqual(test.doc, "kept")

    def test_exclusion_prevents_setup_and_body(self):
        self.robot.write_text(
            "*** Test Cases ***\nNUCLEO Reports Boot And Ready\n"
            "    [Setup]    Fail    Board setup must not execute\n"
            "    Fail    Board body must not execute\n"
            "Safe\n    No Operation\n"
        )
        self.write(dict(self.item, destructive=True), self.script)
        result = subprocess.run(
            [
                sys.executable,
                "-m",
                "robot",
                "--outputdir",
                str(self.root / "output"),
                "--prerunmodifier",
                str(ROOT / "tools/hil/test_descriptions.py") + ":" + str(self.catalog),
                "--exclude",
                "destructive",
                str(self.hil),
            ],
            capture_output=True,
            text=True,
            timeout=15,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        tests = ElementTree.parse(self.root / "output/output.xml").findall(".//test")
        self.assertEqual([test.attrib["name"] for test in tests], ["Safe"])

    def test_catalog_requirement_links_and_physical_safety(self):
        items = load_descriptions(ROOT / "tests/hil/catalog.yaml")
        robot = {item["id"]: item for item in items if "suite" in item}
        allowed_non_destructive = {
            "can.unacked-frame-not-sent",
            "csp-iperf.bench-echo",
            "diagnostics.board-telemetry",
            "firmware-batches.command-retry-board",
            "firmware-batches.utc-board",
            "param-tables.nucleo-uart",
            "stack-margin.thread-room",
            "script.testbench.radio-uhf.holybro.raw-smoke",
            "script.testbench.radio-uhf.holybro.raw_smoke",
            "script.tests.command-retry-smoke",
            "script.tests.csp-iperf-smoke",
            "script.tests.diagnostics-smoke",
            "script.tests.fbo-utc-smoke",
            "script.tests.hk-smoke",
            "script.tests.hil.stm32.nucleo-l496zg.can-tx-accounting",
            "script.tests.hil.stm32.nucleo-l496zg.stack-margin",
            "script.tests.param-tables-smoke",
        }
        physical = [
            item for item in items
            if any(not hardware.startswith("none") for hardware in item["hardware"])
        ]
        self.assertEqual(
            {item["id"] for item in physical if not item["destructive"]},
            allowed_non_destructive,
        )
        self.assertEqual(
            set(robot["fwu.can-both-images"]["requirements"]),
            {
                "BOOT-060",
                "KFSW-BOOT-003",
                "KFSW-BOOT-004",
                "KFSW-BOOT-005",
                "KFSW-FWU-001",
                "KFSW-FWU-006",
                "KFSW-FWU-008",
                "KFSW-FWU-015",
            },
        )

    def test_r1_manifest_backlinks(self):
        verification = {"kind": "physical", "test": "tests/hil/boot.robot",
                        "suite": "Boot", "case": self.item["test"]}
        record = {"id": "BOOT-010", "verification": [verification]}
        self.manifest("tests/requirements/bootloader/requirements.json",
                      {"requirements": [record]})
        self.write(self.item, self.script)
        self.assertIn("BOOT-010: catalog link missing", self.check()[0])
        self.write(dict(self.item, requirements=["BOOT-010"]), self.script)
        self.assertEqual(self.check(), ("ok\n", 0))
        self.write(dict(self.item, requirements=["BOOT-010"]),
                   dict(self.script, requirements=["BOOT-010"]))
        self.assertIn("unbacked requirement: BOOT-010", self.check()[0])
        record["verification"] = [{"kind": "physical", "test": self.script["path"]}]
        self.manifest("tests/requirements/bootloader/requirements.json",
                      {"requirements": [record]})
        self.write(self.item, dict(self.script, requirements=["BOOT-010"]))
        self.assertEqual(self.check(), ("ok\n", 0))
        self.write(self.item, self.script)
        self.assertIn("BOOT-010: catalog link missing", self.check()[0])
        self.write(self.item)
        self.assertIn("requirement script has no catalog entry", self.check()[0])
        self.write(self.item, dict(self.script, requirements=["RECOV-999"]))
        self.assertIn("unknown requirement: RECOV-999", self.check()[0])

    def test_python_unit_selectors_do_not_claim_script_backlinks(self):
        self.manifest("tests/requirements/watchdog/requirements.json", {
            "requirements": [{"id": "WDG-090", "verification": [{
                "kind": "software", "test": "tests/golden-test.py",
                "suite": "GoldenComposition", "case": "test_configuration"}]}]})
        self.write(self.item, self.script)
        self.assertEqual(self.check(), ("ok\n", 0))

    def test_physical_requirement_script_must_be_registered(self):
        (self.root / "tests/unregistered.sh").write_text("#!/bin/sh\n")
        self.manifest("tests/requirements/watchdog/requirements.json", {
            "requirements": [{"id": "WDG-020", "verification": [{
                "kind": "physical", "test": "tests/unregistered.sh"}]}]})
        self.write(self.item, self.script)
        self.assertIn("requirement script has no catalog entry: tests/unregistered.sh", self.check()[0])

    def test_repository_catalog_backlinks(self):
        report, code = self.module.run_check(ROOT / "tests/hil/catalog.yaml",
                                             [str(ROOT / "tests/hil")], repo_root=ROOT)
        self.assertEqual(code, 0, report)


if __name__ == "__main__":
    unittest.main()
