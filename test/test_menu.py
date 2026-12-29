"""Our option in the DATA UTILITY page of hacktribe, with the code of that page.

Only what draws in the screen and what leaves the page is replaced.
"""

import os
import struct
import sys

import unicorn
from emu.machine import A
from test_launch import HACKTRIBE, enter, hacktribe, package, test_launch

VTABLE = 0xC00E31F8
DESTROY, DELETE, EXIT, PREVIOUS, NEXT, ENTER = 0, 1, 2, 4, 5, 6
DRAW = 0xC0061988
LAST_USED = 0xC0691228  # Where the page leaves its number.
TITLE, SECOND, BOTTOM, BAR, LEAVE = 0xC00857E4, 0xC0085828, 0xC0085888, 0xC008A8A8, 0xC0083D28
# Memory, base class, and others that the page calls when it ends.
OTHERS = (0xC0028DCC, 0xC0028DD4, 0xC007F208, 0xC002D5B0, 0xC0030D28, 0xC00828FC, 0xC0060F10)
# Text of a number, name of a sample, and the end of those texts.
NUMBER_TEXT, SAMPLE_TEXT, FREE_TEXT = 0xC0090BA0, 0xC0061924, 0xC00A21D4
PAGE, STACK, BACK, JUMP = 0xC2000000, 0xC2100000, 0xC2200000, 0xC2300000
PRESS, SURE = "press  [ Enter ]", "Are You Sure ?"

TITLES = (
    "EXPORT PATTERN", "EXPORT ALL PATTERN", "IMPORT PATTERN", "IMPORT ALL PATTERN",
    "INITIALIZE PATTERN", "EXPORT AUDIO", "EXPORT P.SET AUDIO", "EXPORT CHAIN AUDIO",
    "IMPORT SAMPLE", "EXPORT SAMPLE", "EXPORT ALL SAMPLE", "CARD FORMAT",
    "FACTORY RESET", "SOFTWARE UPDATE",
)


class Page:
    def __init__(self, out, vsb, number=0, stopped=True):
        self.m = m = hacktribe(out, vsb)
        self.screen, self.bar, self.left, self.launched = {}, None, [], 0
        for a in (TITLE, SECOND, BOTTOM, BAR, LEAVE, NUMBER_TEXT, SAMPLE_TEXT, FREE_TEXT, *OTHERS):
            m.w32(a, 0xE12FFF1E)  # bx lr
            m.uc.hook_add(unicorn.UC_HOOK_CODE, self.called, begin=a, end=a)
        m.uc.mem_write(PAGE, bytes(0x100))
        for off, v in ((0, VTABLE), (32, number), (40, PAGE + 0x100), (44, PAGE + 0x200), (68, PAGE + 0x300)):
            m.w32(PAGE + off, v)
        m.uc.mem_write(PAGE + 37, bytes([stopped]))
        m.uc.mem_write(PAGE + 57, b"\1")
        self.run(DRAW)

    def string(self, a):
        return bytes(self.m.mem(a, 40)).split(b"\0")[0].decode("latin1")

    def called(self, uc, a, size, _):
        r = [uc.reg_read(x) for x in (A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2)]
        if a in (TITLE, SECOND, BOTTOM):
            assert r[0] == PAGE + 0x100
            self.screen[a] = self.string(r[1])
        elif a == BAR:
            assert r[0] == PAGE + 0x200
            self.bar = r[1:]
        elif a == LEAVE:
            self.left.append(r[0])
        elif a == NUMBER_TEXT:
            self.m.uc.mem_write(PAGE + 0x500, b"%d\0" % r[1])
            self.m.w32(r[0], PAGE + 0x500)
        elif a == OTHERS[0]:
            uc.reg_write(A.UC_ARM_REG_R0, PAGE + 0x400)

    def run(self, address):
        uc = self.m.uc
        keep = [getattr(A, f"UC_ARM_REG_R{i}") for i in range(4, 12)]
        for i, r in enumerate(keep):
            uc.reg_write(r, 0x1000 + i)
        uc.reg_write(A.UC_ARM_REG_CPSR, 0x1F)
        uc.reg_write(A.UC_ARM_REG_R0, PAGE)
        uc.reg_write(A.UC_ARM_REG_SP, STACK)
        uc.reg_write(A.UC_ARM_REG_LR, BACK)
        uc.emu_start(address, BACK, count=50_000_000)
        assert uc.reg_read(A.UC_ARM_REG_PC) == BACK, hex(uc.reg_read(A.UC_ARM_REG_PC))
        assert uc.reg_read(A.UC_ARM_REG_SP) == STACK
        assert [uc.reg_read(r) for r in keep] == [0x1000 + i for i in range(8)]

    def do(self, entry):
        self.run(self.m.u32(VTABLE + 4 * entry))
        return self

    @property
    def number(self):
        return self.m.u32(PAGE + 32)

    @property
    def text(self):
        return self.screen[TITLE], self.screen[SECOND] or self.screen[BOTTOM]


def test_round(out, vsb):
    """All options in both directions, the others as they were."""
    p = Page(out, vsb)
    for turn in range(2):
        for k, title in enumerate(TITLES):
            assert p.number == k and p.screen[TITLE] == title, (k, p.text)
            assert p.bar == [k, 14], p.bar
            p.do(NEXT)
        assert p.number == 40 and p.text == ("FREETRIBE APPS", PRESS) and p.bar == [13, 14]
        p.do(NEXT)
    p.do(PREVIOUS)
    assert p.text == ("FREETRIBE APPS", PRESS)
    for k in reversed(range(14)):
        p.do(PREVIOUS)
        assert p.number == k and p.screen[TITLE] == TITLES[k]
    assert not p.left


def test_question(out, vsb):
    """Asks first. Nothing but Enter goes on, and Exit goes one step back."""
    p = Page(out, vsb, 40).do(ENTER)
    assert p.number == 41 and p.text == ("FREETRIBE APPS", SURE)
    assert p.do(NEXT).number == 41 and p.do(PREVIOUS).number == 41
    p.do(EXIT)
    assert p.text == ("FREETRIBE APPS", PRESS) and not p.left
    p.do(EXIT)
    assert p.left == [14], p.left


def test_others(out, vsb, base):
    """Each number does the same as in the original, with every button."""
    for stopped in (True, False):
        for number in range(40):
            for entry in (PREVIOUS, NEXT, EXIT, DESTROY):
                if stopped and (number, entry) in ((0, PREVIOUS), (13, NEXT)):
                    continue  # The new one is between these.
                a, b = (Page(out, x, number, stopped).do(entry) for x in (vsb, base))
                assert (a.number, a.screen, a.bar, a.left) == (b.number, b.screen, b.bar, b.left), (number, entry)
                assert a.m.u32(LAST_USED) == b.m.u32(LAST_USED)
    for number in (2, 4, 6, 11, 12, 13, 21, 22, 28, 35, 36):
        a, b = (Page(out, x, number).do(ENTER) for x in (vsb, base))
        assert (a.number, a.screen, a.bar, a.left) == (b.number, b.screen, b.bar, b.left), number


def test_closed(out, vsb):
    """Never opens with the question, nor with the option while playing."""
    for entry in (DESTROY, DELETE):
        for number in (40, 41):
            p = Page(out, vsb, number).do(entry)
            assert p.m.u32(LAST_USED) == 40
    p = Page(out, vsb, 40, stopped=False)
    assert p.number == 2 and p.screen[TITLE] == TITLES[2] and p.bar == [0, 3], (p.number, p.bar)
    assert p.do(NEXT).number == 4 and p.do(NEXT).number == 12 and p.do(NEXT).number == 2


def test_invalid(out, vsb):
    """Without a program, or with a damaged one, hacktribe goes on."""
    at = package.HEADER + package.ZONE - package.BASE
    empty = vsb[:at] + b"\xff" * 0x20000 + vsb[at + 0x20000 :]
    damaged = bytearray(vsb)
    damaged[at + 0x4000] ^= 0x10
    for bad in (empty, bytes(damaged)):
        p = Page(out, bad, 41).do(ENTER)
        assert p.number == 40 and p.screen[TITLE] == "FREETRIBE APPS"
        assert p.screen[BOTTOM] == "Invalid Data" and not p.left


def pressed(m):
    """Second Enter, with MMU and caches on."""
    m.uc.mem_write(PAGE, bytes(0x100))
    m.w32(PAGE + 32, 41)
    m.uc.mem_write(JUMP, struct.pack("<4I", 0xE59F0000, 0xE59FF000, PAGE, m.u32(VTABLE + 4 * ENTER)))
    enter(m, JUMP)


def main():
    out = sys.argv[1]
    read = lambda name: open(f"{out}/{name}", "rb").read()
    program, menu = read("diag.bin"), read("menu.bin")
    base = package.base_image(HACKTRIBE)
    stored = package.payload(read("launcher.bin"), program)
    vsb, _ = package.package(base, stored, menu)

    other = bytearray(base)
    other[package.HEADER + 0x61A30] ^= 1
    try:
        package.package(bytes(other), stored, menu)
        raise AssertionError("accepted")
    except package.Refused:
        pass

    jobs = {}
    for f, a in (
        (test_round, ()), (test_question, ()), (test_others, (base,)), (test_closed, ()),
        (test_invalid, ()), (test_launch, (program, pressed)),
    ):
        pid = os.fork()
        if not pid:
            code = 1
            try:
                f(out, vsb, *a)
                print(f"  {f.__name__[5:]:10} ok", flush=True)
                code = 0
            finally:
                sys.stderr.flush() if not code else __import__("traceback").print_exc()
                os._exit(code)
        jobs[pid] = f
    sys.exit(any(os.waitstatus_to_exitcode(os.waitpid(p, 0)[1]) for p in jobs))


if __name__ == "__main__":
    main()
