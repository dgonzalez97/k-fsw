#!/usr/bin/env python3
"""Generate HK commands and a Yamcs database from one report definition.

`define` prints the node command, `xtce` writes the mission database, and
`check` compares the definition with a captured parameter list. The definition
sets the field order and widths; sample frames carry no parameter names.
"""

import argparse
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

import yaml

XTCE_NS = "http://www.omg.org/spec/XTCE/20180204"
XSI_NS = "http://www.w3.org/2001/XMLSchema-instance"

# Bridge envelope: 8-byte Unix timestamp and 4-byte sequence number.
ENVELOPE_BYTES = 12

# Widths must match entry_width() in kfsw-services/src/hk/hk.c.
TYPES = {
    "u8": (8, False),
    "u16": (16, False),
    "u32": (32, False),
    "u64": (64, False),
    "i8": (8, True),
    "i16": (16, True),
    "i32": (32, True),
    "i64": (64, True),
    "x8": (8, False),
    "x16": (16, False),
    "x32": (32, False),
    "x64": (64, False),
}
FLOAT_TYPES = {"float": 32, "double": 64}


def check_number(path, fields, key, low, high):
    value = fields.get(key)
    if type(value) is not int or not low <= value <= high:
        raise SystemExit(f"{path}: {key} must be an integer in {low}..{high}")


def has_text(value):
    return isinstance(value, str) and bool(value.strip())


def load(path, csp_version=2):
    try:
        report = yaml.safe_load(Path(path).read_text())
    except (OSError, yaml.YAMLError) as error:
        raise SystemExit(f"{path}: {error}") from error
    if not isinstance(report, dict) or not has_text(report.get("name")):
        raise SystemExit(f"{path}: expected a named report")
    # A second number after 'hk define' selects the remote command.
    check_number(path, report, "report", 0, 15)
    check_number(path, report, "node", 1, 30 if csp_version == 1 else 16382)
    entries = report.get("entries")
    if not isinstance(entries, list) or not 1 <= len(entries) <= 64:
        raise SystemExit(f"{path}: expected 1..64 entries")
    for index, entry in enumerate(entries):
        if not isinstance(entry, dict) or not has_text(entry.get("parameter")):
            raise SystemExit(f"{path}: entry {index} needs a parameter")
        if "as" in entry and not has_text(entry["as"]):
            raise SystemExit(f"{path}: entry {index} needs a nonempty alias")
        check_number(path, entry, "table", 0, 255)
        check_number(path, entry, "offset", 0, 255)
        kind = entry.get("type")
        if not isinstance(kind, str) or (kind not in TYPES and kind not in FLOAT_TYPES):
            raise SystemExit(f"{path}: {entry.get('parameter')} has unsupported type {kind!r}")
    # CONFIG_KFSW_HK_SAMPLE_BYTES includes the ten-byte sample header.
    if 10 + payload_bytes(report) > 240:
        raise SystemExit(f"{path}: sample exceeds 240 bytes")
    return report


def display_name(entry):
    return entry.get("as", entry["parameter"])


def payload_bytes(report):
    total = 0
    for entry in report["entries"]:
        bits = TYPES[entry["type"]][0] if entry["type"] in TYPES else FLOAT_TYPES[entry["type"]]
        total += bits // 8
    return total


def cmd_define(report, _args):
    entries = " ".join(f"{e['table']}:0x{e['offset']:02x}" for e in report["entries"])
    print(f"hk define {report['report']} {entries}")
    return 0


def cmd_check(report, args):
    """Compare the file with a `param listall` capture from a node.

    An entry whose table or offset doesn't match the node would still decode,
    with the wrong values.
    """
    # `table  0xNN  name  type  mode  value`, columns padded with spaces. The
    # node's own listing names the table; a listing over CSP gives its number.
    row = re.compile(r"^(\S+)\s+0x([0-9a-f]{2})\s+(\S+)\s+(\S+)\s")
    seen = {}
    for line in Path(args.capture).read_text().splitlines():
        match = row.match(line.replace("\r", ""))
        if match:
            seen[(match.group(1), int(match.group(2), 16))] = (match.group(3), match.group(4))

    if not seen:
        raise SystemExit(f"{args.capture}: no parameter rows found; is this `param listall` output?")

    problems = []
    for entry in report["entries"]:
        name = entry["parameter"]
        matches = [(k, v) for k, v in seen.items() if v[0] == name]
        if not matches:
            problems.append(f"{name}: the node does not register it")
            continue
        (table, offset), (_, kind) = matches[0]
        if table.isdigit() and int(table) != entry["table"]:
            problems.append(f"{name}: file says table {entry['table']}, node says {table}")
        if offset != entry["offset"]:
            problems.append(f"{name}: file says offset 0x{entry['offset']:02x}, node says 0x{offset:02x}")
        if kind != entry["type"]:
            problems.append(f"{name}: file says {entry['type']}, node says {kind}")

    for problem in problems:
        print(f"MISMATCH {problem}", file=sys.stderr)
    if problems:
        return 1
    print(f"{len(report['entries'])} entries agree with the node")
    return 0


def sub(parent, tag, **attrs):
    return ET.SubElement(parent, f"{{{XTCE_NS}}}{tag}", {k: str(v) for k, v in attrs.items()})


def integer_type(types, name, bits, signed, unit=None, calibration=None, valid=None):
    if calibration:
        node = sub(types, "FloatParameterType", name=name, sizeInBits=32)
    else:
        node = sub(types, "IntegerParameterType", name=name, signed="true" if signed else "false")
        if bits > 32:
            # XTCE takes 32 bits when none are given, and Yamcs cuts the value to that.
            node.set("sizeInBits", str(bits))
    units = sub(node, "UnitSet")
    if unit:
        sub(units, "Unit").text = unit
    encoding = sub(
        node,
        "IntegerDataEncoding",
        sizeInBits=bits,
        encoding="twosComplement" if signed else "unsigned",
    )
    if calibration:
        calibrator = sub(sub(encoding, "DefaultCalibrator"), "PolynomialCalibrator")
        sub(calibrator, "Term", coefficient=calibration.get("intercept", 0.0), exponent=0)
        sub(calibrator, "Term", coefficient=calibration["slope"], exponent=1)
    if valid:
        # Mark the valid range so a reserved value doesn't set the plot scale.
        sub(node, "ValidRange", minInclusive=valid["min"], maxInclusive=valid["max"])
    return node


def float_type(types, name, bits, unit=None):
    node = sub(types, "FloatParameterType", name=name, sizeInBits=bits)
    units = sub(node, "UnitSet")
    if unit:
        sub(units, "Unit").text = unit
    sub(node, "FloatDataEncoding", sizeInBits=bits, encoding="IEEE754_1985")
    return node


def build_xtce(reports):
    root = ET.Element(f"{{{XTCE_NS}}}SpaceSystem", {"name": "kfsw"})
    sub(root, "LongDescription").text = (
        "K-FSW housekeeping. Generated by tools/ground/hk-report.py from the report "
        "definitions under ground-station/reports; edit those, not this file."
    )
    telemetry = sub(root, "TelemetryMetaData")
    types = sub(telemetry, "ParameterTypeSet")
    parameters = sub(telemetry, "ParameterSet")
    containers = sub(telemetry, "ContainerSet")

    # The envelope and the frame header, shared by every report.
    integer_type(types, "gs_time_type", 64, False, unit="ms")
    integer_type(types, "gs_sequence_type", 32, False)
    integer_type(types, "hk_u8_type", 8, False)
    integer_type(types, "hk_u16_type", 16, False)
    integer_type(types, "hk_seconds_type", 32, False, unit="s")

    # KFSW_HK_FLAG_INCOMPLETE is bit 0 and KFSW_HK_FLAG_CLOCK_UNSET bit 1.
    flags = sub(types, "EnumeratedParameterType", name="hk_flags_type")
    sub(flags, "UnitSet")
    sub(flags, "IntegerDataEncoding", sizeInBits=8, encoding="unsigned")
    labels = sub(flags, "EnumerationList")
    for value, label in enumerate(("complete", "incomplete", "complete, clock unset",
                                   "incomplete, clock unset")):
        sub(labels, "Enumeration", value=value, label=label)

    header = [
        ("gs_time_ms", "gs_time_type",
         "When the bridge says the sample was taken. The frame's own clock when it is set, "
         "the host clock when it is not."),
        ("gs_sequence", "gs_sequence_type", "The frame's sequence, restated for Yamcs."),
        ("hk_version", "hk_u8_type", "Housekeeping protocol version."),
        ("hk_report", "hk_u8_type", "Report ID of this sample."),
        ("hk_sequence", "hk_u16_type",
         "Per-report counter. A gap here is a lost sample, not a lost value."),
        ("hk_seconds", "hk_seconds_type",
         "UTC seconds when collection started, or zero if the node's clock was never set. "
         "A remote value cannot be simultaneous with anything, so this is a start, not a snapshot."),
        ("hk_entry_count", "hk_u8_type", "Values in this sample."),
        ("hk_flags", "hk_flags_type",
         "Incomplete means at least one value could not be read and was zero-filled. "
         "The frame does not say which one. Clock unset means hk_seconds is zero."),
    ]
    for name, type_ref, description in header:
        parameter = sub(parameters, "Parameter", name=name, parameterTypeRef=type_ref)
        sub(parameter, "LongDescription").text = description

    frame = sub(containers, "SequenceContainer", name="hk_frame", abstract="true")
    sub(frame, "LongDescription").text = (
        f"The {ENVELOPE_BYTES}-byte bridge envelope and the 10-byte housekeeping header."
    )
    entry_list = sub(frame, "EntryList")
    for name, _, _ in header:
        sub(entry_list, "ParameterRefEntry", parameterRef=name)

    for report in reports:
        add_report(types, parameters, containers, report)

    return root


def add_report(types, parameters, containers, report):
    prefix = report["name"]
    for entry in report["entries"]:
        name = f"{prefix}_{display_name(entry)}"
        type_name = f"{name}_type"
        if entry["type"] in FLOAT_TYPES:
            float_type(types, type_name, FLOAT_TYPES[entry["type"]], entry.get("unit"))
        else:
            bits, signed = TYPES[entry["type"]]
            integer_type(types, type_name, bits, signed, entry.get("unit"),
                         entry.get("calibration"), entry.get("valid_range"))
        parameter = sub(parameters, "Parameter", name=name, parameterTypeRef=type_name)
        description = entry.get("description")
        source = f"Table {entry['table']} offset 0x{entry['offset']:02x}, {entry['parameter']}."
        sub(parameter, "LongDescription").text = (
            f"{description.strip()} {source}" if description else source
        )

    container = sub(containers, "SequenceContainer", name=prefix)
    description = report.get("description")
    if description:
        sub(container, "LongDescription").text = description.strip()
    entry_list = sub(container, "EntryList")
    for entry in report["entries"]:
        sub(entry_list, "ParameterRefEntry", parameterRef=f"{prefix}_{display_name(entry)}")
    base = sub(container, "BaseContainer", containerRef="hk_frame")
    criteria = sub(base, "RestrictionCriteria")
    # A Comparison, not a ComparisonList: the schema needs two entries for a list.
    sub(criteria, "Comparison", parameterRef="hk_report", value=report["report"])


def cmd_xtce(report, args):
    ET.register_namespace("", XTCE_NS)
    root = build_xtce([report])
    ET.indent(root, space="\t")
    xml = ET.tostring(root, encoding="unicode")
    # ElementTree won't write this prefix with a default namespace, so add it by hand.
    xml = xml.replace(
        "<SpaceSystem ",
        f'<SpaceSystem xmlns:xsi="{XSI_NS}" '
        f'xsi:schemaLocation="{XTCE_NS} '
        'https://www.omg.org/spec/XTCE/20180204/SpaceSystem.xsd" ',
        1,
    )
    text = f'<?xml version="1.0" encoding="UTF-8"?>\n{xml}\n'

    if args.output == "-":
        sys.stdout.write(text)
    else:
        Path(args.output).write_text(text)
        print(f"{args.output}: {payload_bytes(report)} bytes of values in report "
              f"{report['report']}, {ENVELOPE_BYTES + 10 + payload_bytes(report)} on the wire")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("definition", help="report definition under ground-station/reports")
    parser.add_argument("--csp-version", type=int, choices=(1, 2), default=2,
                        help="validate node addresses for this link version (default 2)")
    commands = parser.add_subparsers(dest="command", required=True)

    commands.add_parser("define", help="print the hk define command for a node")

    xtce = commands.add_parser("xtce", help="write the Yamcs mission database")
    xtce.add_argument("-o", "--output", default="-", help="destination, or - for stdout")

    check = commands.add_parser("check", help="compare against a node's `param listall` output")
    check.add_argument("capture", help="file holding `param listall` output")

    args = parser.parse_args()
    report = load(args.definition, args.csp_version)
    return {"define": cmd_define, "xtce": cmd_xtce, "check": cmd_check}[args.command](report, args)


if __name__ == "__main__":
    sys.exit(main())
