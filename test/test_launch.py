"""From hacktribe to our program, with the SYSTEM.VSB that would be installed.

Runs the code of hacktribe for its SysEx command 0x57, with MMU and caches on
as it has them. Needs hacktribe, dev branch, next to this repository.
"""

import os
import struct
import sys
import tempfile

from emu.dsp import Dsp
from emu.flash import Flash
from emu.machine import MAGIC, A, Machine
from emu.periph import standard
from test_diag import check
from test_kernel import _disk, _image, _put

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import package

HACKTRIBE = os.environ.get("HACKTRIBE", os.path.join(os.path.dirname(__file__), "../../hacktribe"))
COMMAND_57 = 0xC0170848
COMMAND_END = 0xC0026554
ADDRESS = 0xC06BD84C  # Where hacktribe leaves the address it received.
STACK = 0xC274AA40
TABLE = 0x8001C000  # As the original boot sector, not ours.
ENTRY = 0xC1F00000
FLASH_USED = 0x40000  # The rest takes too long.


def hacktribe(out, vsb):
    """hacktribe when it has received the command to execute an address."""
    m = standard(Machine(out + "/diag.elf"))
    m.dsp = Dsp(m, open(out + "/diag.ldr", "rb").read())
    m.flash = Flash(m)
    m.flash.data[:4] = b"TIPA"
    m.flash.data[0x20000:0x220000] = vsb[package.HEADER :]
    m.uc.mem_write(0xC0000000, b"\xa5" * 0x1000000)
    m.uc.mem_write(0xC0000000, vsb[package.HEADER :])
    for i in range(0x1000):
        to = 0xC00 if i == 0 else i - 0x40 if 0xC40 <= i < 0xC80 else i
        cached = i in (0, 0x800) or 0xC00 <= i < 0xC40
        m.w32(TABLE + 4 * i, to << 20 | (0xC1E if cached else 0xC12))
    m.w32(ADDRESS, package.ZONE)
    return m


def enter(m, to=COMMAND_57):
    """Turn the MMU on, then go on with the code of hacktribe."""
    code = (
        0xE59F0020,  # ldr r0, =TABLE
        0xEE020F10,  # mcr p15, 0, r0, c2, c0, 0
        0xE3A00003,  # mov r0, #3
        0xEE030F10,  # mcr p15, 0, r0, c3, c0, 0
        0xEE110F10,  # mrc p15, 0, r0, c1, c0, 0
        0xE59F1010,  # ldr r1, =0x1005
        0xE1800001,  # orr r0, r0, r1
        0xEE010F10,  # mcr p15, 0, r0, c1, c0, 0
        0xE59FF008,  # ldr pc, =COMMAND_57
        0,
        TABLE,
        0x1005,
        to,
    )
    m.uc.mem_write(ENTRY, struct.pack("<13I", *code))
    m.uc.reg_write(A.UC_ARM_REG_CPSR, 0x1F)
    m.uc.reg_write(A.UC_ARM_REG_SP, STACK - 4)  # Handler takes r7 from here.
    m.w32(STACK - 4, 0x77777777)
    for i, r in enumerate((A.UC_ARM_REG_R4, A.UC_ARM_REG_R5, A.UC_ARM_REG_R6)):
        m.uc.reg_write(r, 0x44444444 + 0x11111111 * i)
    m.uc.reg_write(A.UC_ARM_REG_LR, MAGIC)
    m.pc = ENTRY


def ready(m):
    # Things that hacktribe leaves working.
    m.bus_write(0x01C01030, 0xFFFFFFFF, 4)  # EDMA events
    m.bus_write(0xFFFEE010, 1, 4)  # interrupts


def test_refused(out, vsb):
    """A damaged program changes nothing, hacktribe goes on."""
    bad = bytearray(vsb)
    bad[package.HEADER + package.ZONE - package.BASE + 0x4000] ^= 0x10
    m = hacktribe(out, bytes(bad))
    ready(m)
    enter(m)
    before = m.mem(0xC0000000, 0x200000)
    m.quantum = 1
    while m.pc != package.ZONE:
        m.step()
    m.quantum = 3000
    regs = [getattr(A, f"UC_ARM_REG_R{i}") for i in range(13)]
    values = [m.uc.reg_read(r) for r in regs]
    # Back in the handler, two instructions after the call.
    back = m.uc.reg_read(A.UC_ARM_REG_LR)
    assert back == 0xC0170860, hex(back)
    m.uc.emu_start(package.ZONE, back)
    assert m.uc.reg_read(A.UC_ARM_REG_PC) == back
    assert [m.uc.reg_read(r) for r in regs] == values
    m.uc.emu_start(back, COMMAND_END)
    assert m.uc.reg_read(A.UC_ARM_REG_PC) == COMMAND_END
    assert m.uc.reg_read(A.UC_ARM_REG_R4) == 0x44444444
    assert m.uc.reg_read(A.UC_ARM_REG_R7) == 0x77777777
    assert m.uc.reg_read(A.UC_ARM_REG_SP) == STACK
    assert m.mem(0xC0000000, 0x200000) == before
    assert not m.uc.reg_read(A.UC_ARM_REG_CPSR) & 0xC0


def test_launch(out, vsb, program, start=enter):
    """Our program starts, and is what was stored."""
    m = hacktribe(out, vsb)
    ready(m)
    start(m)
    seen = []

    def arrived():
        if m.pc == 0xC0000000 or (0xC0000000 <= m.pc < 0xC0010000 and not seen):
            seen.append(m.pc)
        return bool(seen)

    m.quantum = 100
    assert m.run(200, arrived), m.where()
    m.quantum = 3000
    assert m.mem(0xC0000000, 0x1000) == program[:0x1000]
    table = struct.unpack("<4096I", m.mem(0x80004000, 0x4000))
    for i, w in enumerate(table):
        cached = 0xC00 <= i <= 0xC3E or i == 0x800
        assert w == i << 20 | (0xC1E if cached else 0xC12), (hex(i), hex(w))
    assert m.uc.reg_read(A.UC_ARM_REG_CPSR) & 0xC0 == 0xC0
    assert not m.bus_read(0x01C01020, 4), "EDMA events are still on"

    # Whole report, with a card which has no copy of the flash yet.
    with tempfile.TemporaryDirectory() as d:
        _put(m, _disk(d, 32, "16", "8"))
        assert m.run(3000, lambda: m.dsp.running), m.where()
        m.w32(m.sym("g_diag_copy_limit"), FLASH_USED)
        assert m.run(40_000, lambda: m.u32(m.sym("g_diag_finished"))), m.where()
        m.run(100)
        card = _image(d, m.sd.card)
        text = card.read("DIAG.TXT").decode()
        assert card.read("FLASH.BIN") == m.flash.data[:FLASH_USED]
    check(text)
    assert "Boot sector 41504954" in text and "Saved FLASH.BIN" in text
    assert "Table 80004000" in text and "Ctrl  0009307d" in text


def main():
    out = sys.argv[1]
    launcher = open(out + "/launcher.bin", "rb").read()
    program = open(out + "/diag.bin", "rb").read()
    stored = package.payload(launcher, program)
    vsb, changed = package.package(package.base_image(HACKTRIBE), stored)
    for f, a in ((test_refused, ()), (test_launch, (program,))):
        f(out, vsb, *a)
        print(f"  {f.__name__[5:]:10} ok")


if __name__ == "__main__":
    main()
