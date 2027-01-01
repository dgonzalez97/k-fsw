#!/usr/bin/env python3
"""Validate requirement records and their repository test references."""

import argparse
import ast
import json
from pathlib import Path
import re
import sys

from jsonschema import Draft202012Validator
from robot.api import TestSuite
import yaml

REPO = Path(__file__).resolve().parents[1]
REQUIREMENTS = REPO / 'tests/requirements/release/requirements.json'
SCHEMA = REPO / 'tests/requirements/release/schema.json'


def unique_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f'duplicate JSON key: {key}')
        result[key] = value
    return result


class ScenarioLoader(yaml.SafeLoader):
    pass


ScenarioLoader.add_constructor(
    yaml.resolver.BaseResolver.DEFAULT_MAPPING_TAG,
    lambda loader, node: unique_keys(loader.construct_pairs(node, deep=True)))


def check_selector(test, verification, identifier):
    suite, case = verification['suite'], verification['case']
    content = test.read_text()
    if test.suffix == '.c' and verification['kind'] == 'software':
        # Ignore declarations mentioned in comments and string literals.
        content = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                         ' ', content, flags=re.DOTALL)
        declarations = re.findall(r'\bZTEST(?:_F|_USER|_USER_F)?\s*\(\s*(\w+)\s*,\s*(\w+)\s*\)', content)
        if declarations.count((suite, case)) == 1:
            return
    elif test.suffix == '.py' and verification['kind'] == 'software':
        try:
            tree = ast.parse(content, filename=str(test))
        except SyntaxError as error:
            raise ValueError(f'{identifier}: invalid Python selector source: {error}') from error
        unittest_names = {alias.asname or 'unittest'
                          for node in tree.body if isinstance(node, ast.Import)
                          for alias in node.names if alias.name == 'unittest'}
        testcase_names = {alias.asname or 'TestCase'
                          for node in tree.body if isinstance(node, ast.ImportFrom)
                          and node.module == 'unittest'
                          for alias in node.names if alias.name == 'TestCase'}
        def is_testcase(base):
            return ((isinstance(base, ast.Name) and base.id in testcase_names)
                    or (isinstance(base, ast.Attribute) and base.attr == 'TestCase'
                        and isinstance(base.value, ast.Name) and base.value.id in unittest_names))
        declarations = [(node.name, method.name)
                        for node in tree.body if isinstance(node, ast.ClassDef)
                        and any(is_testcase(base) for base in node.bases)
                        for method in node.body if isinstance(method, ast.FunctionDef)
                        and method.name.startswith('test_')]
        if declarations.count((suite, case)) == 1:
            return
    elif test.suffix == '.robot':
        parsed = TestSuite.from_file_system(str(test))
        cases = [item for item in parsed.tests if item.name == case]
        kind = 'physical' if verification['kind'] in ('physical', 'hil') else 'software'
        if (suite == parsed.name and len(cases) == 1
                and {tag.lower() for tag in cases[0].tags} & {'software', 'physical'} == {kind}):
            return
    raise ValueError(f'{identifier}: missing or mismatched selector/kind: {suite}.{case} in {test.name}')


def load_requirements(path=REQUIREMENTS, schema_path=SCHEMA, root=REPO):
    schema = json.loads(schema_path.read_text(), object_pairs_hook=unique_keys)
    Draft202012Validator.check_schema(schema)
    records = json.loads(path.read_text(), object_pairs_hook=unique_keys)
    errors = list(Draft202012Validator(schema).iter_errors(records))
    if errors:
        error = errors[0]
        raise ValueError(f'requirements schema at {list(error.absolute_path)}: {error.message}')
    identifiers = set()
    for requirement in records['requirements']:
        identifier = requirement['id']
        if identifier in identifiers:
            raise ValueError(f'duplicate requirement: {identifier}')
        identifiers.add(identifier)
        for verification in requirement['verification']:
            name = verification['test']
            if name == 'none':
                continue
            path = Path(name)
            if path.is_absolute() or '..' in path.parts or path.as_posix() != name:
                raise ValueError(f'{identifier}: invalid test path: {name}')
            test = (root / path).resolve()
            if not test.is_relative_to((root / 'tests').resolve()) or not test.is_file():
                raise ValueError(f'{identifier}: missing or external test: {name}')
            if 'suite' in verification:
                check_selector(test, verification, identifier)
            if 'scenario' in verification:
                check_scenario(test, verification['scenario'], identifier, root)
    return records


def check_scenario(test, scenario, identifier, root):
    if test.suffix != '.c':
        raise ValueError(f'{identifier}: scenario requires a C test source')
    folder = test.parent
    while folder.is_relative_to((root / 'tests').resolve()):
        manifest = folder / 'testcase.yaml'
        if manifest.exists():
            if not manifest.resolve().is_relative_to((root / 'tests').resolve()):
                raise ValueError(f'{identifier}: external scenario manifest: {manifest}')
            data = yaml.load(manifest.read_text(), Loader=ScenarioLoader)
            scenarios = data.get('tests') if isinstance(data, dict) else None
            if (not isinstance(scenarios, dict) or scenario not in scenarios
                    or not isinstance(scenarios[scenario], dict)):
                raise ValueError(f'{identifier}: missing scenario {scenario} in {manifest}')
            return
        folder = folder.parent
    raise ValueError(f'{identifier}: no testcase.yaml for scenario {scenario}')


def load_all(root):
    manifests = sorted((root / 'tests/requirements').glob('*/requirements.json'))
    if not manifests:
        raise ValueError('no requirement manifests')
    components, seen = [], set()
    for path in manifests:
        records = load_requirements(path, root=root)
        for record in records['requirements']:
            if record['id'] in seen:
                raise ValueError(f'duplicate requirement across manifests: {record["id"]}')
            seen.add(record['id'])
        components.append((path.relative_to(root), records))
    return components


def cell(value):
    return str(value).replace('|', '\\|').replace('\n', '<br>')


def render(components):
    lines = ['# Requirements<!-- {#requirements} -->', '',
             '<!-- Generated by tools/requirement_trace.py --write. -->', '',
             'These records describe requirements and available verification. R1 statements',
             'remain `derived` until confirmed. A checked link establishes that a test exists;',
             'it does not establish an execution PASS. Physical verification requires a',
             'separate human-observed HIL run. Missing verification remains explicit below.', '',
             'Sources: `tests/requirements/*/requirements.json`. Regenerate from the repository',
             'with `python3 tools/requirement_trace.py --write`. The quality gate runs `--check`',
             'to reject broken links, duplicate IDs and a stale page without rewriting it.', '',
             'Robot and script backlinks live in `tests/hil/catalog.yaml`. Robot execution',
             'selections (`software.json` and `l496.json`) and their report gates remain',
             'separate from these definitions. See @ref testing for execution evidence.', '',
             '`FILE-040` is reserved and has no requirement record.']
    for path, component in components:
        title = component.get('title', path.parent.name.replace('-', ' ').capitalize())
        lines += ['', f'## {title}', '', f'Source: `{path.as_posix()}`.']
        if 'summary' in component:
            lines += ['', component['summary']]
        for name in ('behaviour', 'failure_modes', 'acceptance'):
            if name not in component:
                continue
            lines += ['', f'### {title}: {name.replace("_", " ")}', '']
            if name == 'failure_modes':
                lines += ['| Failure | Detection | Recovery |', '| --- | --- | --- |']
                lines += ['| ' + ' | '.join(cell(mode[key]) for key in ('mode', 'detection', 'recovery')) + ' |'
                          for mode in component[name]]
            else:
                lines += [f'- {item}' for item in component[name]]
        lines += ['', f'### {title}: requirements', '',
                  '| ID | Requirement | Status / disposition | Verification and gaps |',
                  '| --- | --- | --- | --- |']
        for record in component['requirements']:
            evidence = []
            for item in record['verification']:
                kind = 'physical' if item['kind'] in ('hil', 'physical') else 'software'
                if item['test'] == 'none':
                    evidence.append(f'Missing {kind} verification: {item["reason"]}')
                    continue
                label = f'{kind}: `{item["test"]}`'
                if 'scenario' in item:
                    label += f' scenario `{item["scenario"]}`'
                if 'suite' in item:
                    label += f' `{item["suite"]} :: {item["case"]}`'
                if 'configuration' in item:
                    label += f' ({item["configuration"]})'
                evidence.append(label)
            for key in ('rationale', 'decision'):
                if key in record:
                    evidence.append(f'{key.capitalize()}: {record[key]}')
            status = ' / '.join(record[key] for key in ('status', 'disposition') if key in record) or 'unspecified'
            lines.append('| ' + ' | '.join(map(cell, (record['id'], record['description'], status,
                                                      '; '.join(evidence)))) + ' |')
    return '\n'.join(lines) + '\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('requirements', nargs='?', type=Path, help='one manifest (default: release requirements)')
    parser.add_argument('--root', type=Path, default=REPO, help='repository for --check or --write')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--check', action='store_true', help='validate all manifests and the public page')
    mode.add_argument('--write', action='store_true', help='validate all manifests and regenerate the public page')
    args = parser.parse_args()
    if args.requirements is not None and (args.check or args.write):
        parser.error('a positional manifest cannot be combined with --check or --write')
    try:
        if args.check or args.write:
            components = load_all(args.root.resolve())
            page = args.root / 'docs/requirements/index.md'
            expected = render(components)
            if args.write:
                page.parent.mkdir(parents=True, exist_ok=True)
                page.write_text(expected)
            elif not page.is_file() or page.read_text() != expected:
                raise ValueError('docs/requirements/index.md missing or stale; run --write')
            count = sum(len(records['requirements']) for _, records in components)
        else:
            records = load_requirements(args.requirements or REQUIREMENTS)
            count = len(records['requirements'])
    except (OSError, ValueError, yaml.YAMLError) as error:
        print(f'REQUIREMENTS: FAIL {error}', file=sys.stderr)
        return 1
    print(f'REQUIREMENTS: PASS ({count} requirements; schema and test references)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
