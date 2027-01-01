"""Review one complete hosted FTP and lite interruption campaign offline."""

import argparse
import hashlib
import json
import zlib
from functools import lru_cache
from pathlib import Path

CHECKPOINTS = ("erase-1", "erase-80", "write-512", "write-65536")
CASES = {(p, c) for p in ("ftp", "lite") for c in CHECKPOINTS}
PAYLOAD = bytes((i * 17 + 3) & 255 for i in range(131089))
CANDIDATE = {
    "bytes": len(PAYLOAD),
    "crc32": f"{zlib.crc32(PAYLOAD):08x}",
    "sha256": hashlib.sha256(PAYLOAD).hexdigest(),
}


@lru_cache(maxsize=8)
def expected_slots(start, end, sector, op, offset):
    """Recreate the deterministic seed, reset boundary and complete retry."""
    length = end - start
    if not (
        0 <= start < end <= 0x400000
        and sector > 0
        and len(PAYLOAD) + 2 * sector <= length
        and 0 < offset < length
    ):
        raise ValueError("invalid native flash bounds")
    slot = bytearray(b"\xff" * length)
    if op == "erase":
        slot[offset:] = bytes((i * 31 + 7) % 255 for i in range(start + offset, end))
    else:
        slot[sector : sector + offset] = PAYLOAD[:offset]
    cut = hashlib.sha256(slot).hexdigest()
    slot[:] = b"\xff" * length
    slot[sector : sector + len(PAYLOAD)] = PAYLOAD
    return cut, hashlib.sha256(slot).hexdigest()


def check_case(result, artifacts):
    cut = result["interruption"]
    case = result["protocol"], cut["checkpoint"]
    if case not in CASES:
        raise ValueError(f"unknown case {case}")
    if artifacts["candidate"] != CANDIDATE or any(
        result[k] != v for k, v in CANDIDATE.items()
    ):
        raise ValueError(f"{case} candidate mismatch")
    op, amount = case[1].split("-")
    sector = artifacts["geometry"]["sector"]
    if type(sector) is not int or sector <= 0:
        raise ValueError("invalid sector size")
    offset = int(amount) * (sector if op == "erase" else 1)
    if cut["marker"] != f"@HIL_CUT {op} offset={offset}":
        raise ValueError(f"{case} incorrect reset marker")
    recovery = result["recovery_comparison"]
    geometry = artifacts["geometry"]
    if geometry["offset"] != geometry["start"] + sector:
        raise ValueError(f"{case} incorrect payload offset")
    expected = expected_slots(geometry["start"], geometry["end"], sector, op, offset)
    for snapshot, digest in zip((cut, recovery), expected, strict=True):
        if (
            snapshot["guards_unchanged"] is not True
            or snapshot["slot_sha256"] != digest
        ):
            raise ValueError(f"{case} changed guard or incorrect slot digest")
    return case


def review(records):
    seen = set()
    reference = None
    for result, artifacts in records:
        case = check_case(result, artifacts)
        if case in seen:
            raise ValueError(f"duplicate case {case}")
        seen.add(case)
        identity = (
            result["csp_version"],
            artifacts["fixture_sha256"],
            artifacts["dependency_sha256"],
            artifacts["geometry"],
            result["recovery_comparison"]["slot_sha256"],
        )
        if identity[0] not in (1, 2) or not all(identity):
            raise ValueError(f"{case} incomplete campaign identity")
        if reference is not None and reference != identity:
            raise ValueError(f"{case} inconsistent campaign or recovered slot")
        reference = identity
    if seen != CASES:
        raise ValueError(f"missing cases {sorted(CASES - seen)}")
    return reference[0]


def read_record(folder):
    return tuple(
        json.loads((folder / name).read_text())
        for name in ("result.json", "artifacts.json")
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    try:
        version = review(read_record(path) for path in parser.parse_args().folders)
    except (OSError, KeyError, TypeError, ValueError) as error:
        parser.error(str(error))
    print(f"PASS hosted CSP {version} interruption reports, eight distinct cases")
