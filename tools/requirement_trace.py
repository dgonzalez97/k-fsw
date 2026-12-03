#!/usr/bin/env python3
"""Validate requirement records and their repository test references."""

import argparse
import json
from pathlib import Path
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
            path = Path(name)
            if path.is_absolute() or '..' in path.parts or path.as_posix() != name:
                raise ValueError(f'{identifier}: invalid test path: {name}')
            test = (root / path).resolve()
            if not test.is_relative_to((root / 'tests').resolve()) or not test.is_file():
                raise ValueError(f'{identifier}: missing or external test: {name}')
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
