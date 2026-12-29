"""tools/load.py against a device made of Python, with memory of hacktribe."""

import contextlib
import io
import os
import runpy
import struct
import sys
import tempfile
import zlib

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
HACKTRIBE = os.environ.get("HACKTRIBE", ROOT + "/../hacktribe")
sys.path[:0] = [ROOT + "/tools", HACKTRIBE + "/scripts"]

import mido
import package
from e2_syx_codec import syx_dec, syx_enc

ZONE = package.ZONE - package.BASE
TEXT = ("Welcome\n", "-- CPU\n", "End of report\n", "after\n")


class Fake:
    """Answers as hacktribe, and as its loader after command 0x58."""

    def __init__(self, vsb, alias=True, noise=None):
        self.ram = bytearray(vsb[package.HEADER :])
        self.alias, self.noise = alias, noise
        self.loader, self.got, self.ran = False, bytearray(), None
        self.queue, self.at, self.writes, self.menu = [], None, [], False
        self.sizes = (256, 2048)  # The ones that a device has accepted.

    def put(self, data):
        self.queue.append(mido.Message("sysex", data=data))

    def reply(self, *data):
        self.put([0x42, 0x30, 0, 1, 0x24, *data])

    def where(self, a):
        if a >= 0xC4000000:
            if not self.alias:
                return None
            a -= 0x4000000
        return a - package.BASE

    def text(self):
        for t in TEXT:
            self.put(list(t.encode()))

    def send(self, m):
        d = list(m.data)
        if d[:2] == [0x42, 0x50]:
            return self.put([0x42, 0x50, 1, 0, 0x24, 1, 0, 0, 0, 2, 2, 0, 0])
        c, body = d[5], d[6:]
        if self.loader:
            if c == 0x64:
                self.put([0, 0, 0, 0, 0x76, 0x54, 0x32, 0x10])
            elif c == 0x54:
                self.got += bytes(syx_dec(body))[:256]
                self.put([0x42, 0x30, 0, 1, 0x21])
            elif c == 0x57:
                self.text()
            return
        if c == 0x58:
            self.loader = True
        elif c == 0x52:
            a, n = struct.unpack("<II", bytes(syx_dec(body))[:8])
            i = self.where(a)
            data = bytes(n) if i is None else bytes(self.ram[i : i + n])
            self.reply(0x52, 0, 0, *syx_enc(data))
        elif c == 0x53:
            self.at = struct.unpack("<II", bytes(syx_dec(body))[:8])
            self.reply(0x21)
        elif c == 0x54:
            a, n = self.at
            if n not in self.sizes:
                return self.reply(0x26)
            i = self.where(a)
            if not self.menu:
                assert ZONE <= i and i + n <= ZONE + package.ZONE_SIZE, hex(a)
            data = bytearray(bytes(syx_dec(body))[:n])
            assert len(data) == n
            if self.noise == len(self.writes):
                data[5] ^= 1
            self.ram[i : i + n] = data
            self.writes.append(a)
            self.reply(0x21)
        elif c == 0x57:
            a = struct.unpack("<I", bytes(syx_dec(body))[:4])[0]
            assert a == package.ZONE, hex(a)
            n, crc = struct.unpack_from("<II", self.ram, ZONE + package.FIELDS)
            p = bytes(self.ram[ZONE + self.head : ZONE + self.head + n])
            self.ran = zlib.crc32(p) == crc
            self.text() if self.ran else self.reply(0x23)

    def poll(self):
        return self.queue.pop(0) if self.queue else None

    def __iter__(self):
        while self.queue:
            yield self.queue.pop(0)


def load(dev, launcher, program, *extra):
    with tempfile.TemporaryDirectory() as d:
        open(d + "/p", "wb").write(program)
        report = d + "/report"
        dev.head = os.path.getsize(launcher)
        mido.open_input = mido.open_output = lambda n: dev
        old, sys.argv = sys.argv, ["load.py", "--hacktribe", HACKTRIBE, "--in", "x", "--out", "x", "--report", report, *extra, d + "/p"]
        end = None
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                runpy.run_path(ROOT + "/tools/load.py", run_name="__main__")
        except SystemExit as e:
            end = str(e.code)
        finally:
            sys.argv = old
        return end, open(report).read() if os.path.exists(report) else None


def main():
    out = sys.argv[1]
    launcher = out + "/launcher.bin"
    program = open(out + "/diag.bin", "rb").read()
    head = open(launcher, "rb").read()
    base = package.base_image(HACKTRIBE)
    stored = package.payload(head, program)
    vsb, changed = package.package(base, stored)
    whole = "".join(TEXT[:3])
    use = ("--launcher", launcher)

    dev = Fake(base)
    assert load(dev, launcher, program) == (None, whole)
    assert dev.got[: len(program)] == program

    for alias in (True, False):
        dev = Fake(base, alias)
        assert load(dev, launcher, program, *use) == (None, whole) and dev.ran
        assert dev.ram == vsb[package.HEADER :], "not what SYSTEM.VSB has"
        assert all((a >= 0xC4000000) == alias for a in dev.writes)

    # Something that is not accepted ends it, and nothing is launched.
    dev = Fake(base)
    dev.sizes = ()
    assert "not accepted" in load(dev, launcher, program, *use)[0] and dev.ran is None

    # A shorter program is there, and something else after it.
    busy = bytearray(package.package(base, package.payload(head, program[:2048]))[0])
    dev = Fake(busy)
    assert load(dev, launcher, program, *use) == (None, whole) and dev.ran
    middle = -(-len(stored) // 2048) * 2048 // 2 & ~0xFF
    busy[package.HEADER + ZONE + middle + 9] = 0
    dev = Fake(busy)
    assert "in use" in load(dev, launcher, program, *use)[0] and not dev.writes

    # Almost full: larger blocks would go over the end.
    big = program.ljust(package.PROGRAM_SIZE - len(head) - 32, b"\x55")
    dev = Fake(base)
    assert load(dev, launcher, big, *use) == (None, whole) and dev.ran

    # Only the option of the menu: same as if it was installed.
    menu = open(out + "/menu.bin", "rb").read()
    dev = Fake(vsb)
    dev.menu = True
    end, _ = load(dev, launcher, program, "--menu", out + "/menu.bin")
    assert end is None and dev.ran is None
    assert dev.ram == package.package(base, stored, menu)[0][package.HEADER :]
    n = len(dev.writes)
    assert load(dev, launcher, program, "--menu", out + "/menu.bin")[0] is None and len(dev.writes) == n
    # And with the program, over another one that is installed.
    for old in (base, package.package(base, package.payload(head, program[::-1]))[0]):
        dev = Fake(old)
        dev.menu = True
        assert load(dev, launcher, program, "--menu", out + "/menu.bin", *use)[0] is None and dev.ran is None
        assert dev.ram == package.package(base, stored, menu)[0][package.HEADER :]
        assert min(dev.writes[-3:]) & 0x3FFFFFF < package.ZONE & 0x3FFFFFF, "hooks are not the last"
    dev = Fake(base)
    assert "does not have a program" in load(dev, launcher, program, "--menu", out + "/menu.bin")[0] and not dev.writes
    changed = bytearray(vsb)
    changed[package.HEADER + 0x61A00] ^= 1
    dev = Fake(changed)
    dev.menu = True
    assert "not as expected" in load(dev, launcher, program, "--menu", out + "/menu.bin")[0]
    assert all(a & 0x3FFFFFF >= package.MENU & 0x3FFFFFF for a in dev.writes), "hooks were changed"

    dev = Fake(base, noise=7)
    end, text = load(dev, launcher, program, *use)
    assert "damaged" in end and text is None and dev.ran is False

    dev = Fake(vsb)
    assert load(dev, launcher, program, *use, "--installed") == (None, whole)
    assert dev.ran and not dev.writes

    dev = Fake(base)
    assert "installed" in load(dev, launcher, program, *use, "--installed")[0] and dev.ran is None

    dev = Fake(vsb)
    assert "installed" in load(dev, launcher, program[:-64], *use, "--installed")[0] and dev.ran is None

    other = bytearray(base)
    other[package.HEADER + 0x170850] ^= 1
    dev = Fake(other)
    assert "does not run" in load(dev, launcher, program, *use)[0] and not dev.writes

    busy = bytearray(base)
    busy[package.HEADER + ZONE + 9] = 0
    dev = Fake(busy)
    assert "in use" in load(dev, launcher, program, *use)[0] and not dev.writes

    # Package refuses what it does not know.
    for wrong in (lambda: package.payload(head[:-1], program), lambda: package.payload(head, bytes(package.ZONE_SIZE))):
        try:
            wrong()
        except package.Refused:
            continue
        raise AssertionError("accepted")
    print("  load       ok")


main()
