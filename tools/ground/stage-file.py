#!/usr/bin/env python3
"""Stage a host file in a stopped native_sim node's LittleFS partition.

The flash geometry must match the node's devicetree. A partition that already
holds a filesystem is added to, not replaced. Only an erased partition is
formatted: one that holds data and does not mount is refused, because the
geometry given here is then the likelier mistake.
"""

import argparse
import pathlib
import sys

from littlefs import LittleFS, LittleFSError


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--flash", required=True, help="native_sim flash backing file")
    parser.add_argument("--offset", required=True, help="partition offset, e.g. 0x100000")
    parser.add_argument("--size", required=True, help="partition size, e.g. 0x80000")
    parser.add_argument("--block-size", default="4096")
    parser.add_argument("--flash-size", default="0x200000")
    parser.add_argument("--read-size", default="16")
    parser.add_argument("--prog-size", default="16")
    parser.add_argument("--cache-size", default="64")
    parser.add_argument("--lookahead-size", default="32")
    parser.add_argument("source", help="host file to place")
    parser.add_argument("destination", help="path inside the partition, e.g. /firmware.bin")
    arguments = parser.parse_args()

    offset = int(arguments.offset, 0)
    size = int(arguments.size, 0)
    block_size = int(arguments.block_size, 0)
    flash_size = int(arguments.flash_size, 0)

    if size % block_size != 0:
        print(f"partition size {size} is not a multiple of the block size", file=sys.stderr)
        return 1

    payload = pathlib.Path(arguments.source).read_bytes()
    if len(payload) >= size:
        print(f"{arguments.source} is {len(payload)} bytes and does not fit in {size}",
              file=sys.stderr)
        return 1

    flash = pathlib.Path(arguments.flash)
    # The backing file covers the whole simulated device, so it is padded to
    # full size and the partition is read out of it at its own offset.
    existing = flash.read_bytes() if flash.exists() else b""
    if len(existing) > flash_size or offset + size > flash_size:
        print(f"{flash} has {len(existing)} bytes and the partition ends at "
              f"{offset + size}; --flash-size is {flash_size}", file=sys.stderr)
        return 1
    contents = bytearray(existing.ljust(flash_size, b"\xff"))

    filesystem = LittleFS(
        block_size=block_size,
        block_count=size // block_size,
        read_size=int(arguments.read_size, 0),
        prog_size=int(arguments.prog_size, 0),
        cache_size=int(arguments.cache_size, 0),
        lookahead_size=int(arguments.lookahead_size, 0),
        mount=False,
    )
    filesystem.context.buffer = bytearray(contents[offset : offset + size])
    try:
        filesystem.mount()
    except LittleFSError as error:
        if contents[offset : offset + size].strip(b"\xff"):
            print(f"{flash} holds data at 0x{offset:x} that does not mount: {error}",
                  file=sys.stderr)
            return 1
        filesystem.format()
        filesystem.mount()

    destination = arguments.destination.lstrip("/")
    parent = pathlib.PurePosixPath(destination).parent
    if str(parent) != ".":
        built = ""
        for part in parent.parts:
            built = f"{built}/{part}" if built else part
            try:
                filesystem.mkdir(built)
            except FileExistsError:
                pass

    with filesystem.open(destination, "wb") as handle:
        handle.write(payload)

    image = filesystem.context.buffer
    contents[offset : offset + len(image)] = image
    flash.write_bytes(bytes(contents))

    print(f"staged {len(payload)} bytes as /{destination} "
          f"at 0x{offset:x} in {flash} ({len(image)} byte filesystem)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
