#!/usr/bin/env python3
"""Validate requirement records and their repository test references."""

import argparse
import ast
import json
from pathlib import Path
import re
import sys

from jsonschema import Draft202012Validator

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


def check_selector(test, verification, identifier):
    suite, case = verification['suite'], verification['case']
    content = test.read_text()
    if test.suffix == '.c' and verification['kind'] == 'software':
        # Ignore declarations mentioned in comments and string literals.
        content = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                         ' ', content, flags=re.DOTALL)
        declarations = re.findall(r'\bZTEST\s*\(\s*(\w+)\s*,\s*(\w+)\s*\)', content)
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
        cases = {}
        in_cases = False
        current = None
        for line in content.splitlines():
            if line.startswith('***'):
                in_cases = line.strip() == '*** Test Cases ***'
                current = None
            elif in_cases and line.strip() and not line.startswith(('#', ' ', '\t')):
                current = line.strip()
                if current in cases:
                    raise ValueError(f'{identifier}: duplicate Robot case: {current}')
                cases[current] = set()
            elif current and line.strip().startswith('[Tags]'):
                cases[current].update(re.split(r'\s{2,}|\t+', line.strip())[1:])
        kind = 'physical' if verification['kind'] in ('physical', 'hil') else 'software'
        if (suite == test.stem.replace('_', ' ').title() and case in cases
                and cases[case] & {'software', 'physical'} == {kind}):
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
    return records


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('requirements', nargs='?', type=Path, default=REQUIREMENTS)
    args = parser.parse_args()
    try:
        records = load_requirements(args.requirements)
    except (OSError, ValueError) as error:
        print(f'REQUIREMENTS: FAIL {error}', file=sys.stderr)
        return 1
    print(f'REQUIREMENTS: PASS ({len(records["requirements"])} requirements; schema and test references)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
