"""Peripherals of the AM1802."""

import struct

from .hostdp import AudioLink, HostPort
from .machine import CPU_HZ, Device
from .sd import Mmcsd
from .usb import Usb


class Aintc(Device):
    """Interrupt controller, channel interrupts with nesting levels."""

    def __init__(self, m):
        super().__init__(m, 0xFFFEE000)
        self.enabled, self.status, self.lines = set(), set(), {}
        self.current, self.nest = 0, 0x100
        self.gen, self.irq = 0, 0

    def line(self, n, fn):
        """Level sensitive input."""
        self.lines[n] = fn

    def pulse(self, n):
        self.status.add(n)

    def channel(self, n):
        return self.reg.get(0x400 + (n & ~3), 0) >> 8 * (n & 3) & 0xFF

    def pending(self):
        for n, fn in self.lines.items():
            if n in self.enabled and fn():
                self.status.add(n)
        if not self.gen or not self.irq:
            return False
        p = [
            n
            for n in self.status & self.enabled
            if 2 <= self.channel(n) < self.nest
        ]
        if not p:
            return False
        self.current = min(p, key=lambda n: (self.channel(n), n))
        return True

    def read(self, off, size):
        o = off & ~3
        if o in (0x80, 0x904):
            return self.current if self.pending() else 0x80000000
        if o == 0x1604:
            i = self.current if self.pending() else 0
            return self.reg.get(0x50, 0) + (i << (2 + self.reg.get(0x54, 0)))
        if o == 0x1104:
            return self.nest
        if 0x200 <= o < 0x210 or 0x300 <= o < 0x310 or 0x280 <= o < 0x290:
            s = self.enabled if o >= 0x300 else self.status
            w = (o & 0xF) >> 2
            v = sum(1 << (n - 32 * w) for n in s if n >> 5 == w)
            return v >> 8 * (off & 3)
        return super().read(off, size)

    def write(self, off, val, size):
        self.store(off, val, size)
        bits = [
            (off & 0xF) * 8 + b for b in range(8 * size) if val >> b & 1
        ]
        if off == 0x10:
            self.gen = val & 1
        elif off == 0x1500:
            self.irq = val >> 1 & 1
        elif off == 0x34:
            self.irq |= val & 1
        elif off == 0x38:
            self.irq &= ~(val & 1)
        elif off == 0x20:
            self.status.add(val)
        elif off == 0x24:
            self.status.discard(val)
        elif off == 0x28:
            self.enabled.add(val)
        elif off == 0x2C:
            self.enabled.discard(val)
        elif 0x280 <= off < 0x290:
            self.status.difference_update(bits)
        elif 0x300 <= off < 0x310:
            self.enabled.update(bits)
        elif 0x380 <= off < 0x390:
            self.enabled.difference_update(bits)
        elif off == 0x1104:
            self.nest = val & 0x1FF if val >> 31 else self.channel(self.current)


class Timer(Device):
    """64 bit timer used as two 32 bit timers."""

    def __init__(self, m, base, hz, ints):
        super().__init__(m, base)
        self.hz, self.ints = hz, ints
        self.t0 = [0, 0]
        self.on = [False, False]
        self.gen = [0, 0]
        self.ticks = [0, 0]

    def period(self, i):
        return self.reg.get(0x18 + 4 * i, 0) + 1

    def count(self, i):
        if not self.on[i]:
            return self.reg.get(0x10 + 4 * i, 0)
        t = (self.m.now - self.t0[i]) * self.hz // CPU_HZ
        return t % self.period(i)

    def read(self, off, size):
        if off in (0x10, 0x14):
            # Reads are slow, this also moves busy loops along.
            self.m.busy(self, 30)
            return self.count((off - 0x10) // 4)
        return super().read(off, size)

    def _tick(self, i, gen):
        if gen != self.gen[i]:
            return
        ena = 1 if i == 0 else 1 << 16
        if self.reg.get(0x44, 0) & ena:
            self.reg[0x44] |= ena << 1
            self.m.aintc.pulse(self.ints[i])
        self._schedule(i)

    def _schedule(self, i):
        """Next period, from the start of the timer and not from now."""
        g = self.gen[i]
        self.ticks[i] += 1
        n = self.t0[i] + self.ticks[i] * self.period(i) * CPU_HZ // self.hz
        self.m.at(n, lambda: self._tick(i, g))

    def write(self, off, val, size):
        if off == 0x44:
            old = self.reg.get(off, 0)
            stat = old & 0x000A000A & ~val
            val = (val & ~0x000A000A) | stat
        self.store(off, val, size)
        if off == 0x20:
            for i in range(2):
                on = bool(val >> (6 + 16 * i) & 3)
                if on != self.on[i]:
                    self.on[i] = on
                    self.gen[i] += 1
                    self.t0[i] = self.m.now
                    self.ticks[i] = 0
                    if on:
                        self._schedule(i)


class Uart(Device):
    def __init__(self, m, base, irq):
        super().__init__(m, base)
        self.rx, self.tx, self.on_tx = bytearray(), bytearray(), None
        self.txe = True  # Transmitter empty interrupt not yet reported.
        m.aintc.line(irq, lambda: self.iir() & 1 == 0)

    def iir(self):
        ier = self.reg.get(4, 0)
        if self.rx and ier & 1:
            return 0xC4
        if ier & 2 and self.txe:
            return 0xC2
        return 0xC1

    def read(self, off, size):
        if off == 0 and not self.reg.get(0xC, 0) & 0x80:
            return self.rx.pop(0) if self.rx else 0
        if off == 8:
            v = self.iir()
            if v == 0xC2:
                self.txe = False
            return v
        if off == 0x14:
            return 0x60 | bool(self.rx)
        return super().read(off, size)

    def write(self, off, val, size):
        if off == 0 and not self.reg.get(0xC, 0) & 0x80:
            self.tx.append(val & 0xFF)
            self.txe = True
            if self.on_tx:
                self.on_tx(val & 0xFF)
            return
        if off == 4 and val & 2 and not self.reg.get(4, 0) & 2:
            self.txe = True
        self.store(off, val, size)


class Panel:
    """Control panel, only answers the first message."""

    # What it does with each greeting: how many bytes of the answer arrive.
    answers = ()

    def __init__(self, m, uart):
        self.uart, self.buf, self.messages = uart, bytearray(), []
        uart.on_tx = self.byte

    def byte(self, b):
        self.buf.append(b)
        if len(self.buf) == 5:
            self.messages.append(bytes(self.buf))
            if self.buf[0] == 0x80:
                n, *self.answers = self.answers or (5,)
                self.uart.rx += bytes([0x80, 0, 0, 0, 1])[:n]
            self.buf.clear()


class Gpio(Device):
    """Banks in pairs. Inputs are callables which return a level."""

    def __init__(self, m):
        super().__init__(m, 0x01E26000)
        # Power button is not pressed.
        self.out, self.inputs = {}, {(7, 15): lambda: True}
        # Switches of the card: presence and lock, high if there is none.
        self.inputs[4, 0] = self.inputs[4, 1] = lambda: not (
            m.sd.card and m.sd.card.present
        )
        self.on_change = {}

    def level(self, bank, pin):
        fn = self.inputs.get((bank, pin))
        if fn:
            return bool(fn())
        return bool(self.out.get(bank >> 1, 0) >> (pin + 16 * (bank & 1)) & 1)

    def _set(self, pair, val):
        old = self.out.get(pair, 0)
        self.out[pair] = val & 0xFFFFFFFF
        for (b, p), fn in self.on_change.items():
            if b >> 1 == pair:
                s = p + 16 * (b & 1)
                if (old ^ val) >> s & 1:
                    fn(val >> s & 1)

    def read(self, off, size):
        if 0x10 <= off < 0x10 + 0x28 * 5:
            pair, r = divmod(off - 0x10, 0x28)
            if r & ~3 in (0x04, 0x08, 0x0C):
                return self.out.get(pair, 0)
            if r & ~3 == 0x10:
                v = 0
                for i in range(32):
                    v |= self.level(2 * pair + (i >> 4), i & 15) << i
                return v
        return super().read(off, size)

    def write(self, off, val, size):
        self.store(off, val, size)
        if 0x10 <= off < 0x10 + 0x28 * 5:
            pair, r = divmod(off - 0x10, 0x28)
            if r == 0x04:
                self._set(pair, val)
            elif r == 0x08:
                self._set(pair, self.out.get(pair, 0) | val)
            elif r == 0x0C:
                self._set(pair, self.out.get(pair, 0) & ~val)


class Spi(Device):
    """Master only. Slave is a function of (chip select, byte)."""

    def __init__(self, m, base, irq):
        super().__init__(m, base)
        self.slaves = {}
        self.rx, self.done_at, self.data = None, 0, 0
        self.selected = None
        self.on_select = {}
        self.formats = set()
        self.wait = lambda: False
        self.errors = []
        self.reg[0x4C] = 0xFF
        m.aintc.line(irq, self.vector)

    def _finish(self):
        if self.done_at and self.m.now >= self.done_at:
            self.done_at = 0
            # Device never reports reception if SOMI is not a function pin.
            if self.reg.get(0x14, 0) >> 11 & 1:
                self.rx = self.data

    def vector(self):
        self._finish()
        ena = self.reg.get(0x08, 0)
        if ena >> 8 & 1 and self.rx is not None:
            return 0x24
        if ena >> 9 & 1 and not self.done_at:
            return 0x28
        return 0

    def read(self, off, size):
        if off == 0x10:
            self.m.now += 20
            self._finish()
            return 0x200 | (0x100 if self.rx is not None else 0)
        if off == 0x40:
            self._finish()
            v = self.rx if self.rx is not None else 0
            self.rx = None
            return v
        if off in (0x60, 0x64):
            return self.vector()
        return super().read(off, size)

    def _select(self, csnr, hold):
        cs = csnr if hold is not None else None
        if cs != self.selected:
            old, self.selected = self.selected, cs
            for n, fn in self.on_select.items():
                if old is not None and not old >> n & 1:
                    fn(False)
                if cs is not None and not cs >> n & 1:
                    fn(True)

    def write(self, off, val, size):
        self.store(off, val, size)
        if off & ~3 != 0x3C:
            return
        dat1 = self.reg[0x3C]
        csnr, fmt = dat1 >> 16 & 0xFF, dat1 >> 24 & 3
        if off != 0x3C:
            # New control field ends a transfer which held the select.
            if not dat1 >> 28 & 1:
                self._select(0, None)
            return
        self._finish()
        if self.done_at:
            self.errors.append("written with a byte on the wire")
        if self.rx is not None:
            self.errors.append("receiver overrun")
        self._select(csnr, True)
        f = self.reg.get(0x50 + 4 * fmt, 0)
        self.formats.add((fmt, csnr, f))
        div = (f >> 8 & 0xFF) + 1
        out = 0
        for n, fn in self.slaves.items():
            if not csnr >> n & 1:
                out = fn(val & 0xFF, f)
        self.data = out & 0xFF
        self.done_at = self.m.now + 8 * div * 2
        self.m.after(8 * div * 2, self._finish)
        if not dat1 >> 28 & 1:
            self._select(0, None)


class Edma(Device):
    """EDMA3 channel controller 0, transfers are immediate."""

    def __init__(self, m):
        super().__init__(m, 0x01C00000)
        self.param = bytearray(0x1000)
        self.er = self.eer = self.ipr = self.ier = self.emr = 0
        self.log = []
        self.check = None  # Called with (address, length, is_write).

    def event(self, ch):
        """Hardware event. False if nobody listens."""
        if self.eer >> ch & 1:
            self.run(ch)
            return True
        self.er |= 1 << ch
        return False

    def run(self, ch, chained=0):
        p = self.reg.get(0x100 + 4 * ch, ch << 5) >> 5 & 0x7F
        o = p * 32
        opt, src, ab, dst, bidx, lr, cidx, cc = struct.unpack_from("<8I", self.param, o)
        acnt, bcnt, ccnt = ab & 0xFFFF, ab >> 16, cc & 0xFFFF
        if not acnt or not bcnt or not ccnt:
            if acnt or bcnt or ccnt:  # Dummy, a legal transfer of nothing.
                assert opt & 8 and not opt >> 20 & 1, "dummy set is not static"
                return
            self.emr |= 1 << ch
            self.m.aintc.pulse(12)
            return
        assert not opt & 3, "constant addressing is not supported by peripherals"
        s16 = lambda v: v - 0x10000 if v & 0x8000 else v
        sb, db = s16(bidx & 0xFFFF), s16(bidx >> 16)
        sc, dc = s16(cidx & 0xFFFF), s16(cidx >> 16)
        absync = opt >> 2 & 1
        n = bcnt if absync else 1
        a, b = src, dst
        for _ in range(n):
            self._copy(a, b, acnt, opt)
            a, b = a + sb, b + db
        if absync:
            src, dst, ccnt = src + sc, dst + dc, ccnt - 1
        else:
            bcnt -= 1
            if bcnt:
                src, dst = src + sb, dst + db
            else:
                src, dst, ccnt = src + sc, dst + dc, ccnt - 1
                bcnt = lr >> 16
        last = ccnt == 0
        if last:
            link = lr & 0xFFFF
            if link != 0xFFFF:
                l = link & 0xFFF
                if l >= 0x4000 - 0x4000:
                    self.param[o : o + 32] = self.param[l : l + 32]
            else:
                self.param[o : o + 32] = struct.pack("<8I", 0, 0, 0, 0, 0, 0xFFFF, 0, 0)
        else:
            struct.pack_into(
                "<8I", self.param, o, opt, src & 0xFFFFFFFF, bcnt << 16 | acnt,
                dst & 0xFFFFFFFF, bidx, lr, cidx, ccnt,
            )
        tcc = opt >> 12 & 0x3F
        if opt >> (20 if last else 21) & 1:
            self._complete(tcc)
        if opt >> (22 if last else 23) & 1 and chained < 100000:
            self.run(tcc, chained + 1)

    def _complete(self, tcc):
        """One pulse, only if nothing else was pending."""
        idle = not self.ipr & self.ier & self.reg.get(0x340, 0)
        self.ipr |= 1 << tcc
        if idle and self.ipr & self.ier & self.reg.get(0x340, 0):
            self.m.aintc.pulse(11)

    def _copy(self, src, dst, n, opt):
        if self.check:
            for a, w in ((src, False), (dst, True)):
                if self.m.is_ram(a):
                    self.check(a, n, w)
        if self.m.is_ram(src) and self.m.is_ram(dst):
            self.m.dma_write(dst, self.m.dma_read(src, n))
            return
        # Addresses always increase, a wide array would hit other registers.
        width = 2 if 0x60000000 in (src & ~0xFFF, dst & ~0xFFF) else min(4, n)
        for k in range(0, n, width):
            self.m.dma_write(dst + k, self.m.dma_read(src + k, width))

    def read(self, off, size):
        if 0x4000 <= off < 0x5000:
            return int.from_bytes(self.param[off - 0x4000 : off - 0x4000 + size], "little")
        o = self._shadow(off)
        v = {0x1000: self.er, 0x1020: self.eer, 0x1068: self.ipr,
             0x1050: self.ier, 0x0300: self.emr}.get(o)
        if v is not None:
            return v
        return super().read(off, size)

    @staticmethod
    def _shadow(off):
        # Region 0 view of the global registers.
        return off - 0x1000 if 0x2000 <= off < 0x2200 else off

    def write(self, off, val, size):
        if 0x4000 <= off < 0x5000:
            self.param[off - 0x4000 : off - 0x4000 + size] = val.to_bytes(size, "little")
            return
        self.store(off, val, size)
        o = self._shadow(off)
        if o == 0x1008:
            self.er &= ~val
        elif o == 0x1010:
            for ch in range(32):
                if val >> ch & 1:
                    self.run(ch)
        elif o == 0x1028:
            self.eer &= ~val
        elif o == 0x1030:
            self.eer |= val
            for ch in range(32):
                if val >> ch & self.er >> ch & 1:
                    self.er &= ~(1 << ch)
                    self.run(ch)
        elif o == 0x1058:
            self.ier &= ~val
        elif o == 0x1060:
            self.ier |= val
        elif o == 0x1070:
            self.ipr &= ~val
        elif o == 0x1078:
            if val & 1 and self.ipr & self.ier & self.reg.get(0x340, 0):
                self.m.aintc.pulse(11)
        elif o == 0x0308:
            self.emr &= ~val


class Psc(Device):
    def read(self, off, size):
        if off == 0x128:
            return 0
        if 0x800 <= off < 0xA00:
            return self.reg.get(off + 0x200, 0) & 0x1F | 0xE00
        return super().read(off, size)


class Syscfg(Device):
    def read(self, off, size):
        v = super().read(off, size)
        return v | 0x20000 if off == 0x184 else v


def standard(m):
    """Peripherals of the board, without anything connected to them."""
    m.aintc = m.attach(0xFFFEE000, Aintc(m), 0x2000)
    m.timers = [
        m.attach(b, Timer(m, b, hz, ints))
        for b, hz, ints in (
            (0x01C20000, 24_000_000, (21, 22)),
            (0x01C21000, 24_000_000, (23, 24)),
            (0x01F0C000, 150_000_000, (68, 68)),
            (0x01F0D000, 150_000_000, (96, 96)),
        )
    ]
    m.uart0 = m.attach(0x01C42000, Uart(m, 0x01C42000, 25))
    m.uart1 = m.attach(0x01D0C000, Uart(m, 0x01D0C000, 53))
    m.gpio = m.attach(0x01E26000, Gpio(m))
    m.gpio.inputs[(8, 15)] = lambda: 1
    m.spi0 = m.attach(0x01C41000, Spi(m, 0x01C41000, 20))
    m.spi1 = m.attach(0x01F0E000, Spi(m, 0x01F0E000, 56))
    m.edma = m.attach(0x01C00000, Edma(m), 0x8000)
    m.psc0 = m.attach(0x01C10000, Psc(m, 0x01C10000))
    m.psc1 = m.attach(0x01E27000, Psc(m, 0x01E27000))
    m.syscfg = m.attach(0x01C14000, Syscfg(m, 0x01C14000))
    m.syscfg1 = m.attach(0x01E2C000, Device(m, 0x01E2C000))
    m.emifa = m.attach(0x68000000, Device(m, 0x68000000))
    m.panel = Panel(m, m.uart0)
    m.sd = m.attach(0x01C40000, Mmcsd(m))
    m.host = m.attach(0x60000000, HostPort(m))
    m.link = AudioLink(m, m.host)
    m.usb = m.attach(0x01E00000, Usb(m), 0x800)
    return m
