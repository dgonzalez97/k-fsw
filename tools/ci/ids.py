#!/usr/bin/env python3
"""Refuse a duplicate identifier, or one outside its repository's band.

Parameter tables, commands, event sources and log modules are numbers two nodes
must agree on. The bands live in kfsw-services/include/kfsw/services/ids.h;
this reads them from there and checks every repository of the workspace.

It also refuses a parameter definition that sets the default, validator or
change callback of another type. These members share storage, so the wrong one
would be read as the right one.

Usage: ids.py [workspace]
"""

import pathlib
import re
import sys

IDS_HEADER = "kfsw-services/include/kfsw/services/ids.h"
LOG_HEADER = "kfsw-services/include/kfsw/services/log.h"

# Which band each repository allocates from, and where its sources are.
REPOSITORIES = {
    "k-fsw": ("CORE", ["app"]),
    "kfsw-platform": ("CORE", ["include", "src"]),
    "kfsw-comms": ("CORE", ["include", "src"]),
    "kfsw-services": ("SERVICE", ["include", "src"]),
    "kfsw-modules": ("MODULE", ["."]),
}
SKIPPED_PARTS = {"tests", "third_party", "build", ".git"}

BAND = re.compile(
    r"^[ \t]*#[ \t]*define[ \t]+KFSW_(PARAM_TABLE|COMMAND_ID|EVENT_SOURCE)_"
    r"(CORE|SERVICE|MODULE)_(FIRST|LAST)[ \t]+(\d+)U?\b",
    re.MULTILINE,
)
LOG_MAX = re.compile(r"^[ \t]*#[ \t]*define[ \t]+KFSW_LOG_MODULES_MAX[ \t]+(\d+)U?\b", re.MULTILINE)
NUMBER_DEFINE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(KFSW_\w+)[ \t]+(\d+)U?[ \t]*(?:/[*/].*)?$",
                           re.MULTILINE)
TABLE_FIELD = re.compile(r"\.table\s*=\s*([A-Z0-9_]+?)U?\s*[,}]")
SOURCE_ENUM = re.compile(r"^[ \t]*(KFSW_EVENT_SOURCE_\w+)\s*=\s*(\d+)U?\s*,", re.MULTILINE)
LOG_ENUM = re.compile(r"enum\s+kfsw_log_module\s*\{(.*?)\}", re.DOTALL)
BAND_NAME = re.compile(r"_(CORE|SERVICE|MODULE)_(FIRST|LAST)$")

PARAM_TYPE = re.compile(r"\.type\s*=\s*(\w+)")
PARAM_MEMBER = re.compile(r"\.(default_value|validate|changed|apply|(?:default|validate|changed)"
                          r"_(?:text|data))\s*(?:\.\w+\s*)?=")


class Found:
    def __init__(self, name, value, repository, path):
        self.name = name
        self.value = value
        self.repository = repository
        self.path = path

    def where(self):
        return f"{self.name} = {self.value} ({self.path})"


def strip_comments(text):
    return re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text,
                  flags=re.DOTALL)


def sources(workspace):
    for repository, (_band, roots) in REPOSITORIES.items():
        for root in roots:
            base = workspace / repository / root
            if not base.is_dir():
                continue
            for path in sorted(base.rglob("*")):
                if path.suffix not in (".c", ".h") or not path.is_file():
                    continue
                if SKIPPED_PARTS.intersection(path.relative_to(workspace).parts):
                    continue
                text = path.read_text(errors="replace")
                yield repository, path.relative_to(workspace), text


def read_bands(workspace):
    text = (workspace / IDS_HEADER).read_text(errors="replace")
    bands = {}
    for kind, band, end, value in BAND.findall(text):
        bands.setdefault((kind, band), {})[end] = int(value)
    log_max = LOG_MAX.search(text)
    return bands, int(log_max.group(1)) if log_max else None


def collect(workspace):
    """Every table, command and event source, with the repository that defines it."""
    files = list(sources(workspace))
    defines = {}
    for repository, path, text in files:
        for name, value in NUMBER_DEFINE.findall(strip_comments(text)):
            defines.setdefault(name, []).append(Found(name, int(value), repository, path))

    found = {"PARAM_TABLE": [], "COMMAND_ID": [], "EVENT_SOURCE": []}
    problems = []
    for name, places in defines.items():
        if name.startswith("KFSW_COMMAND_ID_") and not BAND_NAME.search(name):
            found["COMMAND_ID"].extend(places)
        if name.startswith("KFSW_EVENT_SOURCE_") and not BAND_NAME.search(name):
            found["EVENT_SOURCE"].extend(places)

    for repository, path, text in files:
        clean = strip_comments(text)
        for name, value in SOURCE_ENUM.findall(clean):
            found["EVENT_SOURCE"].append(Found(name, int(value), repository, path))
        if "kfsw_param_definition_set" not in clean:
            continue
        for token in TABLE_FIELD.findall(clean):
            if token.isdigit():
                found["PARAM_TABLE"].append(Found(f"table {token}", int(token), repository, path))
            elif token in defines:
                found["PARAM_TABLE"].extend(defines[token])
            else:
                problems.append(f"{path}: table {token} is not a number this check can read")
    return found, problems


def enclosing_block(text, position):
    """The initializer around a position, without the blocks nested in it."""
    depth = 0
    start = position
    while start > 0:
        start -= 1
        if text[start] == "}":
            depth += 1
        elif text[start] == "{":
            if depth == 0:
                break
            depth -= 1
    kept = []
    depth = 0
    for char in text[start + 1:]:
        if char == "}":
            if depth == 0:
                break
            depth -= 1
        elif char == "{":
            depth += 1
        elif depth == 0:
            kept.append(char)
    return "".join(kept)


def check_param_members(workspace):
    """Each parameter definition sets only the members its type reads."""
    failures = []
    count = 0
    for _repository, path, text in sources(workspace):
        clean = strip_comments(text)
        for match in PARAM_TYPE.finditer(clean):
            members = PARAM_MEMBER.findall(enclosing_block(clean, match.start()))
            if not members:
                continue
            count += 1
            name = match.group(1)
            line = clean.count("\n", 0, match.start()) + 1
            if not name.startswith("KFSW_PARAM_"):
                failures.append(f"{path}:{line}: type {name} is not one this check can read")
                continue
            kind = {"KFSW_PARAM_STRING": "text", "KFSW_PARAM_DATA": "data"}.get(name, "")
            for member in members:
                suffix = member.rpartition("_")[2] if member.endswith(("_text", "_data")) else ""
                if suffix != kind:
                    failures.append(f"{path}:{line}: a {name} parameter sets .{member}")
    return failures, count


def log_modules(workspace):
    match = LOG_ENUM.search(strip_comments((workspace / LOG_HEADER).read_text(errors="replace")))
    if match is None:
        return None
    modules = []
    value = -1
    for item in match.group(1).split(","):
        item = item.strip()
        if not item:
            continue
        name, _, explicit = item.partition("=")
        value = int(explicit.strip().rstrip("U")) if explicit.strip() else value + 1
        if name.strip() != "KFSW_LOG_MODULE_COUNT":
            modules.append(Found(name.strip(), value, "kfsw-services", LOG_HEADER))
    return modules


def check_kind(kind, entries, bands):
    failures = []
    by_value = {}
    seen = set()
    for entry in entries:
        key = (entry.name, entry.value)
        if key in seen:
            continue
        seen.add(key)
        by_value.setdefault(entry.value, []).append(entry)
        band = REPOSITORIES[entry.repository][0]
        limits = bands.get((kind, band))
        if limits is None or "FIRST" not in limits or "LAST" not in limits:
            failures.append(f"{kind}: {IDS_HEADER} has no {band} band")
            continue
        if not limits["FIRST"] <= entry.value <= limits["LAST"]:
            failures.append(
                f"{kind}: {entry.where()} is outside the {band} band "
                f"{limits['FIRST']}..{limits['LAST']} of {entry.repository}"
            )
    for value, names in sorted(by_value.items()):
        if len({entry.name for entry in names}) > 1:
            listed = "; ".join(entry.where() for entry in names)
            failures.append(f"{kind}: {value} is given out twice: {listed}")
    return failures, len(seen)


def main(argv):
    workspace = pathlib.Path(argv[1]).resolve() if len(argv) > 1 else \
        pathlib.Path(__file__).resolve().parents[3]
    if not (workspace / IDS_HEADER).is_file():
        print(f"ERROR: no band header at {workspace / IDS_HEADER}")
        return 1

    bands, log_max = read_bands(workspace)
    found, failures = collect(workspace)
    counts = []
    for kind in ("PARAM_TABLE", "COMMAND_ID", "EVENT_SOURCE"):
        kind_failures, count = check_kind(kind, found[kind], bands)
        failures.extend(kind_failures)
        counts.append(f"{count} {kind.lower().replace('_', ' ')}s")

    modules = log_modules(workspace)
    if modules is None or log_max is None:
        failures.append("LOG_MODULE: the module enum or KFSW_LOG_MODULES_MAX was not found")
    else:
        values = {}
        for module in modules:
            values.setdefault(module.value, []).append(module.name)
            if not 0 <= module.value < log_max:
                failures.append(f"LOG_MODULE: {module.where()} is outside 0..{log_max - 1}")
        for value, names in sorted(values.items()):
            if len(names) > 1:
                failures.append(f"LOG_MODULE: {value} is given out twice: {', '.join(names)}")
        counts.append(f"{len(modules)} log modules")

    member_failures, definitions = check_param_members(workspace)
    failures.extend(member_failures)

    if failures:
        print("IDS RESULT: FAIL")
        for line in failures:
            print(f"  {line}")
        return 1
    print(f"IDS: {', '.join(counts)}, each unique and in its band")
    print(f"IDS: {definitions} parameter definitions set only members of their own type")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
