"""AM1802 model for running Freetribe binaries on a computer.

Unicorn executes ARM instructions, peripherals are modelled in Python from the
reference manual (spruh84c). Good for logic, register sequences and interrupts.
Not a measurement of speed: caches and bus timing are not modelled.
"""

import heapq
import struct
import sys

try:
    import unicorn
except ImportError:
    import site

    sys.path.append(site.getusersitepackages())
    import unicorn

from unicorn import arm_const as A

CPU_HZ = 300_000_000
MAGIC = 0xFFFF1F00  # Return address of functions called from Python.

MODE_IRQ, MODE_SVC, MODE_SYS = 0x12, 0x13, 0x1F


class Device:
    """Register file, subclasses add behaviour."""

    waited = False  # Read in the same loop as a timer.

    def __init__(self, m, base):
        self.m, self.base, self.reg = m, base, {}

    def read(self, off, size):
        return self.reg.get(off & ~3, 0) >> 8 * (off & 3)

    def write(self, off, val, size):
        self.store(off, val, size)

    def store(self, off, val, size):
        o, s = off & ~3, 8 * (off & 3)
        mask = ((1 << 8 * size) - 1) << s
        self.reg[o] = (self.reg.get(o, 0) & ~mask) | ((val << s) & mask)


class Fault(Exception):
    pass


class Machine:
    def __init__(self, elf=None, quantum=3000):
        self.uc = unicorn.Uc(
            unicorn.UC_ARCH_ARM, unicorn.UC_MODE_ARM | unicorn.UC_MODE_ARM926
        )
        self.now = 0  # CPU cycles.
        self.quantum = quantum
        self.events = []
        self.eseq = 0
        self.symbols = {}
        self.devices = {}
        self.swi = False
        self.stop = False
        self.random = None  # Interrupt at any instruction, if set.
        self.sleep_cycles = 0
        self.irq_count = {}
        self.fault = None
        self.pc = 0xC0000000
        self.last, self.repeats, self.cut = None, 0, False

        for base, size in (
            (0xC0000000, 0x4000000),
            (0x80000000, 0x20000),
            (0xFFFF0000, 0x2000),
        ):
            self.uc.mem_map(base, size)

        for base, size in (
            (0x01C00000, 0x100000),
            (0x01D00000, 0x100000),
            (0x01E00000, 0x100000),
            (0x01F00000, 0x100000),
            (0x60000000, 0x1000),
            (0x68000000, 0x1000),
            (0xB0000000, 0x1000),
            (0xFFFEE000, 0x2000),
        ):
            self.uc.mmio_map(base, size, self._read, base, self._write, base)

        self.instructions = 0
        self.uc.hook_add(unicorn.UC_HOOK_INTR, self._intr)
        self.uc.hook_add(unicorn.UC_HOOK_MEM_INVALID, self._invalid)

        if elf:
            self.load_elf(elf)

    # Memory.

    def load_elf(self, path):
        d = open(path, "rb").read()
        self.pc, phoff, shoff = struct.unpack_from("<III", d, 24)
        phn, _, shn = struct.unpack_from("<HHH", d, 44)

        for i in range(phn):
            t, o, _, pa, fs = struct.unpack_from("<5I", d, phoff + 32 * i)
            if t == 1 and fs:
                self.uc.mem_write(pa, d[o : o + fs])

        for i in range(shn):
            _, t, _, _, o, size, link, _, _, ent = struct.unpack_from(
                "<10I", d, shoff + 40 * i
            )
            if t == 2:
                so = struct.unpack_from("<I", d, shoff + 40 * link + 16)[0]
                for k in range(o, o + size, ent):
                    n, v, sz, info = struct.unpack_from("<IIIB", d, k)
                    name = d[so + n : d.index(b"\0", so + n)].decode()
                    if info & 15 in (1, 2):
                        self.symbols[name.split(".")[0]] = v
                    elif info == 0x10:  # Of the linker script.
                        self.symbols.setdefault(name, v)

    def sym(self, name):
        return self.symbols[name]

    def u8(self, a):
        return self.uc.mem_read(a, 1)[0]

    def u32(self, a):
        return struct.unpack("<I", self.uc.mem_read(a, 4))[0]

    def w32(self, a, v):
        self.uc.mem_write(a, struct.pack("<I", v & 0xFFFFFFFF))

    def mem(self, a, n):
        return bytes(self.uc.mem_read(a, n))

    def cstr(self, a):
        s = b""
        while (c := self.u8(a)) and len(s) < 200:
            s, a = s + bytes([c]), a + 1
        return s.decode(errors="replace")

    # Devices.

    def attach(self, base, dev, size=0x1000):
        for a in range(base, base + size, 0x400):
            self.devices[a] = dev
        return dev

    def find(self, a):
        return self.devices.get(a & ~0x3FF)

    def bus_read(self, a, size):
        d = self.find(a)
        if d is None:
            return 0
        if d is not self.last and not d.waited:
            self.last = None
        return d.read(a - d.base, size) & ((1 << 8 * size) - 1)

    def bus_write(self, a, v, size):
        d = self.find(a)
        if d is not None:
            d.write(a - d.base, v, size)

    def is_ram(self, a):
        return 0xC0000000 <= a < 0xC4000000 or 0x80000000 <= a < 0x80020000

    def dma_read(self, a, n):
        if self.is_ram(a):
            return self.mem(a, n)
        return self.bus_read(a, n).to_bytes(n, "little")

    def dma_write(self, a, data):
        if self.is_ram(a):
            self.uc.mem_write(a, data)
        else:
            self.bus_write(a, int.from_bytes(data, "little"), len(data))

    def _read(self, uc, off, size, base):
        try:
            return self.bus_read(base + off, size)
        except Exception as e:  # Unicorn swallows exceptions.
            self.fault = e
            uc.emu_stop()
            return 0

    def _write(self, uc, off, size, val, base):
        try:
            self.bus_write(base + off, val, size)
        except Exception as e:
            self.fault = e
            uc.emu_stop()

    def _invalid(self, uc, access, a, size, val, u):
        self.fault = Fault(
            f"invalid access {a:#x} at pc {uc.reg_read(A.UC_ARM_REG_PC):#x} "
            f"lr {uc.reg_read(A.UC_ARM_REG_LR):#x}"
        )
        return False

    def _intr(self, uc, n, u):
        if n == 2:
            self.swi = True
        else:
            self.fault = Fault(f"exception {n} at {uc.reg_read(A.UC_ARM_REG_PC):#x}")
        uc.emu_stop()

    # Time.

    def after(self, cycles, fn):
        self.eseq += 1
        heapq.heappush(self.events, (self.now + int(cycles), self.eseq, fn))

    def at(self, cycle, fn):
        """Like `after`, at an absolute time. Does not drift if repeated."""
        self.eseq += 1
        heapq.heappush(self.events, (int(cycle), self.eseq, fn))

    def after_us(self, us, fn):
        self.after(us * CPU_HZ // 1_000_000, fn)

    def ms(self):
        return self.now * 1000 / CPU_HZ

    def busy(self, dev, cycles):
        """Time spent polling a device. Long waits move faster."""
        if self.last is dev:
            self.repeats += 1
        else:
            self.last, self.repeats = dev, 0
        self.now += min(cycles << self.repeats // 100, 6000)
        if self.events and self.events[0][0] <= self.now and not self.cut:
            # Something is due, do not finish the slice.
            self.cut = True
            self.uc.emu_stop()

    def _run_events(self):
        while self.events and self.events[0][0] <= self.now:
            heapq.heappop(self.events)[2]()

    def exception(self, mode, vector, lr):
        cpsr = self.uc.reg_read(A.UC_ARM_REG_CPSR)
        self.uc.reg_write(A.UC_ARM_REG_CPSR, (cpsr & ~0x3F) | 0x80 | mode)
        self.uc.reg_write(A.UC_ARM_REG_SPSR, cpsr)
        self.uc.reg_write(A.UC_ARM_REG_LR, lr)
        self.pc = 0xFFFF0000 + vector

    def step(self):
        """Run a slice, then deliver events and interrupts."""
        n = self.quantum
        if self.random:
            n = self.random.randrange(1, n)
        if self.events:
            n = max(1, min(n, self.events[0][0] - self.now))
        try:
            self.uc.emu_start(self.pc, MAGIC, count=n)
        except unicorn.UcError as e:
            if self.fault is None:
                self.fault = Fault(f"{e} pc {self.uc.reg_read(A.UC_ARM_REG_PC):#x}")
        if self.fault:
            f, self.fault = self.fault, None
            raise f

        self.pc = self.uc.reg_read(A.UC_ARM_REG_PC)
        self.now += n // 4 if self.cut else n
        self.cut = False

        if self.swi:
            self.swi = False
            self.exception(MODE_SVC, 0x08, self.pc)
        elif self.pc != MAGIC and self.is_ram(self.pc - 4):
            # Wait for interrupt: MCR p15, 0, Rd, c7, c0, 4.
            if self.u32(self.pc - 4) & 0x0FFF0FFF == 0x0E070F90:
                while not self.aintc.pending() and self.events:
                    self.sleep_cycles += max(0, self.events[0][0] - self.now)
                    self.now = max(self.now, self.events[0][0])
                    self._run_events()

        self._run_events()

        cpsr = self.uc.reg_read(A.UC_ARM_REG_CPSR)
        if not cpsr & 0x80 and self.pc != MAGIC and self.aintc.pending():
            self._interrupt()

    def _interrupt(self):
        i = self.aintc.current
        self.irq_count[i] = self.irq_count.get(i, 0) + 1
        self.exception(MODE_IRQ, 0x18, self.pc + 4)

    def run(self, ms=None, until=None):
        """Run until condition is true. False if time runs out."""
        end = self.now + int(ms * CPU_HZ / 1000) if ms else None
        while True:
            if until and until():
                return True
            if end is not None and self.now >= end:
                return until is None
            self.step()

    def count(self):
        """Start counting in `instructions`."""

        def block(uc, a, size, u):
            self.instructions += size // 4

        self.uc.ctl_flush_tb()  # Or code that has already run is not counted.
        self.uc.hook_add(unicorn.UC_HOOK_BLOCK, block)

    def in_main(self):
        """Not in an interrupt nor in a critical section."""
        return self.uc.reg_read(A.UC_ARM_REG_CPSR) & 0x9F == MODE_SYS

    def call(self, fn, *args, ms=2000, stack=0xC3F00000):
        """Call a function by name with interrupts enabled."""
        if isinstance(fn, str):
            fn = self.sym(fn)
        self.uc.reg_write(A.UC_ARM_REG_CPSR, MODE_SYS)
        self.uc.reg_write(A.UC_ARM_REG_SP, stack - 8 * 4)
        regs = (A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3)
        for r, v in zip(regs, args):
            self.uc.reg_write(r, v & 0xFFFFFFFF)
        for i, v in enumerate(args[4:]):
            self.w32(stack - 32 + 4 * i, v)
        self.uc.reg_write(A.UC_ARM_REG_LR, MAGIC)
        self.pc = fn
        if not self.run(ms, lambda: self.pc == MAGIC):
            raise Fault(f"timeout at pc {self.pc:#x}")
        # Short functions end before the first chance to interrupt them.
        while self.in_main() and self.aintc.pending():
            self._interrupt()
            if not self.run(ms, lambda: self.pc == MAGIC):
                raise Fault(f"timeout in interrupt at pc {self.pc:#x}")
        return self.uc.reg_read(A.UC_ARM_REG_R0)

    def where(self, pc=None):
        """Name of the function which contains the program counter."""
        pc = self.pc if pc is None else pc
        best = max(
            ((v, n) for n, v in self.symbols.items() if v & ~1 <= pc),
            default=(0, "?"),
        )
        return f"{best[1]}+{pc - best[0]:#x}"
