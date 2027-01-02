#!/usr/bin/env python3
# Vendored from dgonzalez97/robot-terminal-runner, src/test_descriptions.py
# commit 3ce5f98fc3e0b1216b97470c175b5f30391a5b8d; MIT, see LICENSE.robot-terminal-runner.
# K-FSW extensions: script descriptions, repository coverage and requirement links.
"""YAML descriptions for Robot Framework tests.

A catalog lists each test with a purpose, tags, hardware, and related
fields. Load it to validate the file, pass it to Robot Framework as a
pre-run modifier, or check it against suite files.

Pre-run modifier::

    robot --prerunmodifier tools/hil/test_descriptions.py:catalog.yaml tests/

Check::

    python tools/hil/test_descriptions.py check catalog.yaml tests/
"""

import argparse
import json
import math
import os
from pathlib import Path, PurePosixPath
import sys

import yaml
from robot.api import SuiteVisitor, TestSuite
from robot.errors import DataError
from robot.output import LOGGER


# Fields every test entry must have. Order is the order used in errors.
REQUIRED_KEYS = (
    "id",
    "suite",
    "test",
    "purpose",
    "tags",
    "requirements",
    "hardware",
    "duration_s",
    "destructive",
    "preconditions",
    "evidence",
)

_STRING_LIST_KEYS = (
    "tags",
    "requirements",
    "hardware",
    "preconditions",
    "evidence",
)


class DescriptionError(Exception):
    """A catalog is missing, unreadable, or not valid."""


class _UniqueKeyLoader(yaml.SafeLoader):
    """Safe loader that rejects duplicate keys inside one mapping."""


def _construct_mapping(loader, node):
    mapping = {}
    for key_node, value_node in node.value:
        key = loader.construct_object(key_node, deep=True)
        if not isinstance(key, str):
            raise DescriptionError("mapping keys must be strings")
        if key in mapping:
            line = 0
            if key_node.start_mark is not None:
                line = key_node.start_mark.line + 1
            raise DescriptionError("duplicate key %r at line %d" % (key, line))
        mapping[key] = loader.construct_object(value_node, deep=True)
    return mapping


_UniqueKeyLoader.add_constructor(
    yaml.resolver.BaseResolver.DEFAULT_MAPPING_TAG,
    _construct_mapping,
)


def _fail(path, label, message):
    if label:
        raise DescriptionError("%s: %s: %s" % (path, label, message))
    raise DescriptionError("%s: %s" % (path, message))


def _label(index, item):
    if isinstance(item, dict):
        for key in ("id", "test"):
            value = item.get(key)
            if isinstance(value, str) and value.strip():
                return value.strip()
    return "item %d" % index


def _non_empty_string(path, label, key, value):
    if not isinstance(value, str) or not value.strip():
        _fail(path, label, "%s: expected a non-empty string" % key)
    return value.strip()


def _string_list(path, label, key, value):
    if isinstance(value, str) or not isinstance(value, list):
        _fail(path, label, "%s: expected a list of non-empty strings" % key)
    cleaned = []
    for item in value:
        if not isinstance(item, str) or not item.strip():
            _fail(
                path,
                label,
                "%s: expected a list of non-empty strings" % key,
            )
        cleaned.append(item.strip())
    return cleaned


def _duration(path, label, value):
    if value is None:
        return None
    # bool is a subclass of int; a YAML yes/no must not become a duration.
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        _fail(
            path,
            label,
            "duration_s: expected a non-negative number or null",
        )
    if not math.isfinite(value) or value < 0:
        _fail(
            path,
            label,
            "duration_s: expected a non-negative number or null",
        )
    return value


def _boolean(path, label, key, value):
    if not isinstance(value, bool):
        _fail(path, label, "%s: expected a bool" % key)
    return value


def _catalog_items(path, data):
    if data is None:
        _fail(path, None, "catalog is empty")
    if isinstance(data, list):
        return data
    if isinstance(data, dict):
        unknown = sorted(str(key) for key in data if key != "tests")
        if unknown:
            _fail(path, None, "unknown keys: %s" % ", ".join(unknown))
        if "tests" not in data:
            _fail(
                path,
                None,
                "expected a list of tests or a mapping with the key 'tests'",
            )
        tests = data["tests"]
        if not isinstance(tests, list):
            _fail(path, None, "tests: expected a list of test mappings")
        return tests
    _fail(
        path,
        None,
        "expected a list of tests or a mapping with the key 'tests'",
    )


def _validate_item(path, index, item, seen_ids, seen_tests):
    if not isinstance(item, dict):
        _fail(path, "item %d" % index, "expected a mapping")
    label = _label(index, item)
    kind = item.get("kind", "robot")
    if kind not in ("robot", "script"):
        _fail(path, label, "kind: expected robot or script")
    required = REQUIRED_KEYS
    if kind == "script":
        required = tuple(
            key for key in REQUIRED_KEYS if key not in ("suite", "test")
        ) + ("kind", "path")
    unknown = sorted(str(key) for key in item if key not in (*required, "kind"))
    if unknown:
        _fail(path, label, "unknown keys: %s" % ", ".join(str(key) for key in unknown))
    missing = [key for key in required if key not in item]
    if missing:
        _fail(path, label, "missing required keys: %s" % ", ".join(missing))
    cleaned = {
        "id": _non_empty_string(path, label, "id", item["id"]),
        "purpose": _non_empty_string(path, label, "purpose", item["purpose"]),
        "duration_s": _duration(path, label, item["duration_s"]),
        "destructive": _boolean(path, label, "destructive", item["destructive"]),
    }
    for key in _STRING_LIST_KEYS:
        cleaned[key] = _string_list(path, label, key, item[key])
    label = cleaned["id"]
    if cleaned["id"] in seen_ids:
        _fail(path, label, "duplicate id '%s'" % cleaned["id"])
    seen_ids.add(cleaned["id"])
    if kind == "script":
        name = _non_empty_string(path, label, "path", item["path"])
        try:
            _relative_path(name)
        except DescriptionError as error:
            _fail(path, label, str(error))
        if name != item["path"]:
            _fail(path, label, "path: expected a canonical repository-relative path")
        cleaned.update(kind="script", path=name)
        test_key = ("script", name)
    else:
        for key in ("suite", "test"):
            cleaned[key] = _non_empty_string(path, label, key, item[key])
        test_key = (cleaned["suite"], cleaned["test"])
    if test_key in seen_tests:
        _fail(
            path,
            label,
            "duplicate test '%s :: %s'" % test_key,
        )
    seen_tests.add(test_key)
    return cleaned


def load_descriptions(path):
    """Load and validate a YAML test-description catalog.

    Args:
        path: Path to a catalog. The file is either a list of test
            mappings or a mapping with a single key, ``tests``.

    Returns:
        A list of description dicts. String fields are stripped.
        ``duration_s`` is a number or None.

    Raises:
        DescriptionError: The file cannot be read or is not a valid
            catalog. The message names the file and, when there is one,
            the test.
    """
    path = str(path)
    try:
        with open(path, "r", encoding="utf-8") as handle:
            text = handle.read()
    except OSError as err:
        raise DescriptionError(
            "%s: cannot read catalog: %s" % (path, err.strerror)
        ) from err
    try:
        data = yaml.load(text, Loader=_UniqueKeyLoader)
    except DescriptionError as err:
        message = str(err)
        prefix = path + ":"
        if message.startswith(prefix):
            raise
        raise DescriptionError("%s: %s" % (path, message)) from err
    except yaml.YAMLError as err:
        raise DescriptionError("%s: invalid YAML: %s" % (path, err)) from err
    items = _catalog_items(path, data)
    seen_ids = set()
    seen_tests = set()
    loaded = []
    for index, item in enumerate(items, start=1):
        loaded.append(_validate_item(path, index, item, seen_ids, seen_tests))
    return loaded


def _duration_text(value):
    if value is None:
        return "unknown"
    if isinstance(value, float) and value.is_integer():
        value = int(value)
    return "%ss" % (value,)


def _bullet_lines(items):
    if not items:
        return ["- none"]
    return ["- %s" % item for item in items]


def format_documentation(item):
    """Return the Robot documentation text for one description."""
    lines = [
        item["id"],
        "",
        item["purpose"],
        "",
        "Requirements: %s" % (", ".join(item["requirements"]) or "none"),
        "Hardware: %s" % (", ".join(item["hardware"]) or "none"),
        "Duration: %s" % _duration_text(item["duration_s"]),
        "Destructive: %s" % ("yes" if item["destructive"] else "no"),
        "Preconditions:",
    ]
    lines.extend(_bullet_lines(item["preconditions"]))
    lines.append("Evidence:")
    lines.extend(_bullet_lines(item["evidence"]))
    return "\n".join(lines)


class DescriptionModifier(SuiteVisitor):
    """Set test documentation and tags from a YAML catalog.

    Robot Framework loads a pre-run modifier from a file path by
    instantiating the class whose name matches the module. The alias
    ``test_descriptions`` below is that class, so this works::

        robot --prerunmodifier tools/hil/test_descriptions.py:catalog.yaml tests/

    A test is updated when its parent suite name and its name both match
    an entry. Documentation is replaced. Tags are added. Existing tags
    are kept. When ``destructive`` is true, the tag ``destructive`` is
    added as well.
    """

    def __init__(self, catalog):
        descriptions = load_descriptions(catalog)
        self._selected = set(json.loads(os.environ.get("KFSW_HIL_CASE_IDS", "[]")))
        self._by_test = {}
        for item in descriptions:
            if item.get("kind", "robot") == "robot":
                self._by_test[(item["suite"], item["test"])] = item

    def visit_test(self, test):
        parent = test.parent
        suite_name = parent.name if parent is not None else ""
        item = self._by_test.get((suite_name, test.name))
        if item is None:
            return
        test.doc = format_documentation(item)
        if item["tags"]:
            test.tags.add(list(item["tags"]))
        if item["destructive"]:
            test.tags.add("destructive")
        if item["id"] in self._selected:
            test.tags.add("kfsw:selected")


# File-path modifiers must be a class with the module's name.
test_descriptions = DescriptionModifier


def _parse_suite(path):
    """Parse one robot path without printing suite warnings on stdout."""
    saved = getattr(LOGGER, "_auto_register_console_logger", None)
    if saved is not None:
        LOGGER._auto_register_console_logger = False
    try:
        return TestSuite.from_file_system(path)
    except DataError as err:
        raise DescriptionError("%s: %s" % (path, err)) from err
    finally:
        if saved is not None:
            LOGGER._auto_register_console_logger = saved


def _iter_tests(suite):
    for test in suite.tests:
        yield suite.name, test.name
    for child in suite.suites:
        for pair in _iter_tests(child):
            yield pair


def collect_tests(paths):
    """Return ``(suite name, test name)`` pairs from robot paths.

    The suite name is the name of the suite that contains the test, which
    for a file is the name Robot Framework derives from that file.
    """
    found = []
    seen = set()
    for path in paths:
        suite = _parse_suite(path)
        for pair in _iter_tests(suite):
            if pair not in seen:
                seen.add(pair)
                found.append(pair)
    return found


def format_report(missing, stale):
    """Format the check report. ``missing`` and ``stale`` are sorted."""
    if not missing and not stale:
        return "ok\n"
    lines = []
    if missing:
        lines.append("tests with no description:")
        for suite_name, test_name in missing:
            lines.append("- %s :: %s" % (suite_name, test_name))
    if stale:
        lines.append("descriptions whose test no longer exists:")
        for item in stale:
            lines.append("- %s: %s :: %s" % (item["id"], item["suite"], item["test"]))
    return "\n".join(lines) + "\n"


# These are infrastructure, rather than independently executable bench tests.
SCRIPT_EXCLUSIONS = frozenset(
    {
        "tests/hil/run.sh",
        "tests/hil/preflight.sh",
        "tests/hil/shapes.sh",
        "tests/hil/resources/board.sh",
        "tests/hil/stm32/nucleo-l496zg/can-up.sh",
        "tests/hil/fwu/can-images.sh",
        "tests/hil/resources/clear-parameters.sh",
        "tests/hil/resources/refill-attempts.sh",
        "tests/hil/software-preflight.py",
        "tests/hil/resources/Ground.py",
        "tests/hil/resources/4800baud_link.py",
    }
)
STANDALONE_SCRIPTS = (
    "boards/nucleo_l496zg/gpio_ctrl/run.sh",
    "hil-smoke.sh",
    "hk-smoke.sh",
    "uart-csp-smoke.sh",
    "param-tables-smoke.sh",
    "diagnostics-smoke.py",
    "csp-iperf-smoke.py",
    "command-retry-smoke.py",
    "fbo-utc-smoke.py",
    "journal-smoke.py",
)
REQUIREMENT_MANIFESTS = (
    "tests/requirements/software.json",
    "tests/requirements/l496.json",
    "tests/requirements/boot-update/requirements.json",
    "tests/requirements/release/requirements.json",
)


def _relative_path(name):
    path = PurePosixPath(name)
    if (
        path.is_absolute()
        or ".." in path.parts
        or path.as_posix() != name
        or "\\" in name
        or "\0" in name
        or not path.parts
    ):
        raise DescriptionError(f"invalid repository-relative path: {name}")
    return path


def _repository_file(root, name):
    path = root / _relative_path(name)
    if not path.resolve().is_relative_to(root):
        raise DescriptionError(f"external repository path: {name}")
    if not path.is_file():
        raise DescriptionError(f"missing repository file: {name}")
    return path


def discover_scripts(root):
    """Find bench scripts in declared roots and registered standalone paths."""
    found = set()
    for directory in ("tests/hil", "testbench"):
        for path in (root / directory).rglob("*"):
            if path.suffix in (".sh", ".py") and path.is_file():
                name = path.relative_to(root).as_posix()
                if name not in SCRIPT_EXCLUSIONS:
                    _repository_file(root, name)
                    found.add(name)
    for name in STANDALONE_SCRIPTS:
        path = root / "tests" / name
        if path.is_file():
            _repository_file(root, "tests/" + name)
            found.add("tests/" + name)
    return found


def _robot_sources(paths):
    by_test = {}

    def visit(suite, parents=()):
        hierarchy = (*parents, suite.name)
        for test in suite.tests:
            key = (suite.name, test.name)
            source = Path(test.source).resolve()
            by_test.setdefault(key, []).append((source, hierarchy))
        for child in suite.suites:
            visit(child, hierarchy)

    for path in paths:
        visit(_parse_suite(path))
    for key, sources in by_test.items():
        if len(sources) > 1:
            raise DescriptionError(f"ambiguous Robot identity: {key[0]} :: {key[1]}")
    return by_test


def _requirement_errors(root, descriptions, sources):
    known = set()
    selectors = []
    script_links = {}
    physical_scripts = set()
    manifests = set(REQUIREMENT_MANIFESTS)
    manifests.update(path.relative_to(root).as_posix()
                     for path in (root / "tests/requirements").glob("*/requirements.json"))
    for name in sorted(manifests):
        path = _repository_file(root, name)
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
            for record in data.get("required", []):
                known.add(record["id"])
                selectors.append(
                    (
                        record["id"],
                        record["source"],
                        tuple(record["suite"]),
                        record["test"],
                    )
                )
            for record in data.get("requirements", []):
                known.add(record["id"])
                for verification in record["verification"]:
                    source = verification["test"]
                    if source.endswith((".sh", ".py")) and "suite" not in verification:
                        script_links.setdefault(source, set()).add(record["id"])
                        if verification.get("kind") in ("physical", "hil"):
                            physical_scripts.add(source)
                    if source.endswith(".robot"):
                        selectors.append(
                            (
                                record["id"],
                                source,
                                verification["suite"],
                                verification["case"],
                            )
                        )
        except (
            OSError,
            ValueError,
            KeyError,
            TypeError,
            AttributeError,
            IndexError,
        ) as error:
            raise DescriptionError(
                f"{path}: invalid requirement manifest: {error}"
            ) from error
    errors = []
    by_test = {
        (item["suite"], item["test"]): item
        for item in descriptions
        if item.get("kind", "robot") == "robot"
    }
    for item in descriptions:
        for identifier in item["requirements"]:
            if identifier not in known:
                errors.append(f"{item['id']}: unknown requirement: {identifier}")
    robot_links = {}
    registered_scripts = {item["path"] for item in descriptions if item.get("kind") == "script"}
    required_scripts = physical_scripts | (script_links.keys() & discover_scripts(root))
    for source in sorted(required_scripts - registered_scripts):
        errors.append(f"requirement script has no catalog entry: {source}")
    for identifier, source, suite, case in selectors:
        leaf = suite[-1] if isinstance(suite, tuple) else suite
        actual = sources.get((leaf, case), [])
        expected = _repository_file(root, source).resolve()
        matches = len(actual) == 1 and actual[0][0] == expected
        if isinstance(suite, tuple):
            matches = matches and actual[0][1] == suite
        if not matches:
            errors.append(
                f"{identifier}: missing or mismatched Robot selector: {source} :: {suite} :: {case}"
            )
        else:
            robot_links.setdefault((leaf, case), set()).add(identifier)
            if identifier not in by_test.get((leaf, case), {}).get("requirements", []):
                errors.append(f"{identifier}: catalog link missing: {suite} :: {case}")
    for item in descriptions:
        if item.get("kind", "robot") == "robot":
            backed = robot_links.get((item["suite"], item["test"]), set())
        else:
            backed = script_links.get(item["path"], set())
            for identifier in sorted(backed - set(item["requirements"])):
                errors.append(
                    f"{identifier}: catalog link missing: {item['path']}"
                )
        for identifier in sorted(set(item["requirements"]) - backed):
            errors.append(f"{item['id']}: unbacked requirement: {identifier}")
    return errors


def _project_errors(root, descriptions, sources):
    scripts = {item["path"] for item in descriptions if item.get("kind") == "script"}
    present = discover_scripts(root)
    errors = []
    for name in sorted(present - scripts):
        errors.append(f"script with no description: {name}")
    for name in sorted(scripts):
        _repository_file(root, name)
        if name not in present:
            errors.append(f"script outside declared inventory: {name}")
    errors.extend(_requirement_errors(root, descriptions, sources))
    return errors


def run_check(catalog, robot_paths, *, repo_root=None):
    """Compare ``catalog`` with robot files or directories.

    Returns:
        A pair ``(report, exit_code)``. The exit code is 0 when every
        test has a description and every description names a test that
        is present, and 1 otherwise.
    """
    descriptions = load_descriptions(catalog)
    sources = _robot_sources(robot_paths)
    present = set(sources)
    by_test = {}
    for item in descriptions:
        if item.get("kind", "robot") == "robot":
            by_test[(item["suite"], item["test"])] = item
    described = set(by_test)
    missing = sorted(present - described)
    stale = [by_test[key] for key in sorted(described - present)]
    code = 0 if not missing and not stale else 1
    report = format_report(missing, stale)
    scripts = [item for item in descriptions if item.get("kind") == "script"]
    if scripts and repo_root is None:
        raise DescriptionError("script coverage requires --repo-root")
    if repo_root is not None:
        errors = _project_errors(Path(repo_root).resolve(), descriptions, sources)
        if errors:
            report = (report if code else "") + "\n".join(errors) + "\n"
            code = 1
    return report, code


def main(argv=None):
    """Run the command line. Returns a process exit code."""
    if argv is None:
        argv = sys.argv[1:]
    parser = argparse.ArgumentParser(
        prog="python tools/hil/test_descriptions.py",
        description="Check YAML descriptions of Robot Framework tests.",
    )
    subparsers = parser.add_subparsers(dest="command")
    check = subparsers.add_parser(
        "check",
        help="List undescribed tests and descriptions with no test.",
    )
    check.add_argument("catalog", help="Path to the YAML catalog.")
    check.add_argument(
        "robot_paths",
        nargs="+",
        help="Robot Framework files or directories.",
    )
    check.add_argument(
        "--repo-root", type=Path, help="Enable K-FSW script and requirement checks."
    )
    try:
        args = parser.parse_args(argv)
    except SystemExit as err:
        code = err.code
        return code if isinstance(code, int) else 2
    if args.command != "check":
        parser.print_help(sys.stderr)
        return 2
    try:
        report, code = run_check(
            args.catalog, args.robot_paths, repo_root=args.repo_root
        )
    except DescriptionError as err:
        print(str(err), file=sys.stderr)
        return 1
    sys.stdout.write(report)
    return code


if __name__ == "__main__":
    sys.exit(main())
