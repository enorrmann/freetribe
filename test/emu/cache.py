"""Checks that CPU and DMA agree on what is in memory.

The emulator has no data cache, so a missing clean or invalidate would never
be noticed. This follows the state of each line of some buffers, assuming the
worst: that lines stay in cache until somebody takes them out, and that they
could be written back at any time.
"""

import struct

import unicorn
from unicorn import arm_const as A

LINE = 32
CLEAN, INV, CLEAN_INV = 0xE070F3A, 0xE070F36, 0xE070F3E  # MCR p15, 0, Rd, c7.


class Cache:
    def __init__(self, m, regions):
        self.m, self.errors, self.ops = m, [], 0
        self.lines, self.stale = {}, set()
        self.regions = [(a, a + n) for a, n in regions]
        # Nobody knows what was there before.
        for a, b in self.regions:
            for l in range(a // LINE, -(-b // LINE)):
                self.lines[l] = "dirty"
            m.uc.hook_add(
                unicorn.UC_HOOK_MEM_READ | unicorn.UC_HOOK_MEM_WRITE,
                self._cpu, begin=a, end=b - 1,
            )
        start, end = 0xC0000000, 0xC0100000
        code = m.mem(start, end - start)
        for i, (w,) in enumerate(struct.iter_unpack("<I", code)):
            if w & 0xF0000000 == 0xE0000000 and w & 0x0FFF0FFF in (CLEAN, INV, CLEAN_INV):
                m.uc.hook_add(
                    unicorn.UC_HOOK_CODE, self._op, (w & 0x0FFF0FFF, w >> 12 & 15),
                    begin=start + 4 * i, end=start + 4 * i,
                )
        m.edma.check = self._dma

    def _error(self, what, line):
        if len(self.errors) < 20:
            pc = self.m.uc.reg_read(A.UC_ARM_REG_PC)
            self.errors.append(f"{what} at {line * LINE:#x} in {self.m.where(pc)}")

    def _cpu(self, uc, access, a, size, val, u):
        for l in {a // LINE, (a + size - 1) // LINE}:
            if l in self.stale:
                self._error("old data in cache", l)
            if access == unicorn.UC_MEM_WRITE:
                self.lines[l] = "dirty"
            else:
                self.lines.setdefault(l, "clean")

    def _op(self, uc, address, size, u):
        op, rd = u
        self.ops += 1
        l = uc.reg_read(A.UC_ARM_REG_R0 + rd) // LINE
        if op == CLEAN:
            if self.lines.get(l):
                self.lines[l] = "clean"
            return
        if op == INV and self.lines.get(l) == "dirty":
            self._error("invalidate loses changes", l)
        self.lines.pop(l, None)
        self.stale.discard(l)

    def _dma(self, a, n, write):
        for l in range(a // LINE, (a + n - 1) // LINE + 1):
            state = self.lines.get(l)
            if state == "dirty":
                self._error("DMA write under dirty line" if write else "DMA reads old data", l)
            elif state and write:
                self.stale.add(l)
