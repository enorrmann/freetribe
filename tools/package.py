#!/usr/bin/env python3
"""Make a SYSTEM.VSB with a program stored where hacktribe has nothing.

The result is hacktribe, dev branch, without a single byte changed outside of
a part of it that is empty. It is installed like any other update, it starts
the same as before, and the program runs only when it is asked to:

    tools/load.py --installed

With --menu there is also an option at the end of DATA UTILITY which runs it.
That changes seven words of hacktribe, all of them of that page. The program is
then cpu/src/apps/launcher, which starts any other from the card.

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

# Option of the menu, at the end of it. The rest is for launcher and program.
MENU = 0xC01FFB00
MENU_SIZE = 0x400
MENU_MAGIC = b"FTM1"
PROGRAM_SIZE = MENU - ZONE

MAGIC = b"FTL1"
FIELDS = 8  # Offset of size and CRC in the launcher.
LAUNCHER_SIZE = 640


class Refused(Exception):
    pass


def payload(launcher, program):
    """Launcher and program, as they are stored in the empty part."""
    if launcher[4:8] != MAGIC or len(launcher) != LAUNCHER_SIZE:
        raise Refused("this is not the launcher")
    program = program.ljust(-(-len(program) // 32) * 32, b"\0")
    data = bytearray(launcher + program)
    struct.pack_into("<II", data, FIELDS, len(program), zlib.crc32(program))

    if len(data) > PROGRAM_SIZE:
        raise Refused(f"it does not fit, {len(data)} bytes of {PROGRAM_SIZE}")
    return bytes(data)


def hooks(menu, base):
    """Words of hacktribe that change with the menu, by address."""
    magic, count = struct.unpack_from("<4sI", menu)
    if magic != MENU_MAGIC or len(menu) > MENU_SIZE:
        raise Refused("this is not the menu")

    words = {}
    for k in range(count):
        where, old, new = struct.unpack_from("<3I", menu, 8 + 12 * k)
        if struct.unpack_from("<I", base, HEADER + where - BASE)[0] != old:
            raise Refused(f"this version of hacktribe has something else at {where:#x}")
        if new & 1:
            new = 0xEA000000 | (new - 1 - where - 8) >> 2 & 0xFFFFFF  # B new
        words[where] = struct.pack("<I", new)
    return words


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


def package(base, stored, menu=None):
    result = bytearray(base)
    parts = {ZONE: stored}
    allowed = set(range(HEADER + ZONE - BASE, HEADER + ZONE - BASE + ZONE_SIZE))
    if menu:
        words = hooks(menu, base)
        parts |= {MENU: menu, **words}
        allowed |= {HEADER + a - BASE + k for a in words for k in range(4)}
    for a, data in parts.items():
        at = HEADER + a - BASE
        result[at : at + len(data)] = data

    # Looked at again, byte by byte.
    changed = [i for i in range(len(base)) if base[i] != result[i]]
    if len(result) != len(base) or not allowed.issuperset(changed):
        raise Refused("something changed outside of the empty part")
    return bytes(result), changed


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("program", type=Path, help="cpu.bin")
    p.add_argument("output", type=Path, help="SYSTEM.VSB")
    p.add_argument("--launcher", type=Path, default=Path("cpu/build/launcher.bin"))
    p.add_argument("--menu", type=Path, help="menu.bin, adds the option to DATA UTILITY")
    p.add_argument("--hacktribe", type=Path, default=Path("../hacktribe"))
    a = p.parse_args()

    for x in (a.program, a.launcher, a.menu):
        if x and not x.is_file():
            sys.exit(f"{x} does not exist, build it first")
    try:
        base = base_image(a.hacktribe)
        stored = payload(a.launcher.read_bytes(), a.program.read_bytes())
        result, changed = package(base, stored, a.menu and a.menu.read_bytes())
    except Refused as e:
        sys.exit(f"Refused: {e}")

    a.output.parent.mkdir(parents=True, exist_ok=True)
    a.output.write_bytes(result)

    inside = [x for x in changed if x >= HEADER + ZONE - BASE]
    first, last = (x - HEADER + BASE for x in (inside[0], inside[-1]))
    print(f"{a.output}: {len(result)} bytes, sha256 {hashlib.sha256(result).hexdigest()}")
    print(f"Program uses {len(stored) // 1024} KB of {PROGRAM_SIZE // 1024} KB")
    print(f"Compared with hacktribe, {first:#x} to {last:#x} is different")
    words = sorted({x - HEADER + BASE & ~3 for x in changed if x < HEADER + ZONE - BASE})
    print("Outside of the empty part:", " ".join(map(hex, words)) or "nothing")


if __name__ == "__main__":
    main()
