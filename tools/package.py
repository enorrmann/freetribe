#!/usr/bin/env python3
"""Make a SYSTEM.VSB with a program stored where hacktribe has nothing.

The result is hacktribe, dev branch, without a single byte changed outside of
a part of it that is empty. It is installed like any other update, it starts
the same as before, and the program runs only when it is asked to:

    tools/load.py --installed

The result contains firmware of Korg. Keep it for yourself.
"""

import argparse
import hashlib
import struct
import sys
import zlib
from pathlib import Path

HEADER = 0x100  # Of the update file.
BASE = 0xC0000000
SIZE = 0x200000

# Not used by hacktribe. The last 16 bytes of the firmware are a mark.
ZONE = 0xC01A2100
ZONE_SIZE = 0x5DE00

MAGIC = b"FTL1"
FIELDS = 8  # Offset of size and CRC in the launcher.


class Refused(Exception):
    pass


def payload(launcher, program):
    """Launcher and program, as they are stored in the empty part."""
    if launcher[4:8] != MAGIC or len(launcher) % 32:
        raise Refused("this is not the launcher")
    program = program.ljust(-(-len(program) // 32) * 32, b"\0")
    data = bytearray(launcher + program)
    struct.pack_into("<II", data, FIELDS, len(program), zlib.crc32(program))

    if len(data) > ZONE_SIZE:
        raise Refused(f"it does not fit, {len(data)} bytes of {ZONE_SIZE}")
    return bytes(data)


def base_image(hacktribe):
    """Firmware of the dev branch, which must be the known one."""
    path = Path(hacktribe) / "hacked-SYSTEM.VSB"
    known = Path(hacktribe) / "hash" / "hacked-SYSTEM.VSB.sha"
    if not path.is_file() or not known.is_file():
        raise Refused(f"{path} and {known} are needed")

    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != known.read_text().split()[0]:
        raise Refused(f"{path} is not the one that its repository describes")
    if len(data) != HEADER + SIZE or not data.startswith(b"KORG SYSTEM FILE"):
        raise Refused(f"{path} is not an update file")

    at = HEADER + ZONE - BASE
    if data[at : at + ZONE_SIZE].strip(b"\xff"):
        raise Refused("this version of hacktribe uses the part that we need")
    return data


def package(base, stored):
    at = HEADER + ZONE - BASE
    result = base[:at] + stored + base[at + len(stored) :]

    # Looked at again, byte by byte.
    changed = [i for i in range(len(base)) if base[i] != result[i]]
    if len(result) != len(base) or changed[0] < at or changed[-1] >= at + ZONE_SIZE:
        raise Refused("something changed outside of the empty part")
    return result, changed


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("program", type=Path, help="cpu.bin")
    p.add_argument("output", type=Path, help="SYSTEM.VSB")
    p.add_argument("--launcher", type=Path, default=Path("cpu/build/launcher.bin"))
    p.add_argument("--hacktribe", type=Path, default=Path("../hacktribe"))
    a = p.parse_args()

    for x in (a.program, a.launcher):
        if not x.is_file():
            sys.exit(f"{x} does not exist, build it first")
    try:
        base = base_image(a.hacktribe)
        stored = payload(a.launcher.read_bytes(), a.program.read_bytes())
        result, changed = package(base, stored)
    except Refused as e:
        sys.exit(f"Refused: {e}")

    a.output.parent.mkdir(parents=True, exist_ok=True)
    a.output.write_bytes(result)

    first, last = (x - HEADER + BASE for x in (changed[0], changed[-1]))
    print(f"{a.output}: {len(result)} bytes, sha256 {hashlib.sha256(result).hexdigest()}")
    print(f"Program uses {len(stored) // 1024} KB of {ZONE_SIZE // 1024} KB")
    print(f"Compared with hacktribe, only {first:#x} to {last:#x} is different")


if __name__ == "__main__":
    main()
