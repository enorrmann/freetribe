"""MMC/SD controller and card. Records what a real one would not accept."""

import struct

from .machine import CPU_HZ, Device

DATDNE, BSYDNE, RSPDNE, TOUTRD, TOUTRS, TRNDNE = 1, 2, 4, 8, 16, 1 << 12
CRCWR, CRCRD, CRCRS, DXRDY, DRRDY = 32, 64, 128, 512, 1024
IDLE, READY, IDENT, STBY, TRAN, DATA, RCV, PRG = range(8)


class Card:
    def __init__(self, blocks=1 << 15, high_capacity=True, high_speed=True,
                 version2=True, max_hz=50_000_000, needs_stop=False,
                 busy_us=lambda n: 200, access_us=lambda n: 100):
        self.needs_stop = needs_stop  # To confirm the end of a write.
        self.busy_us, self.access_us = busy_us, access_us
        self.reads = self.writes = 0
        self.blocks, self.hc, self.v2 = blocks, high_capacity, version2
        self.can_hs, self.max_hz = high_speed, max_hz
        self.data = {}
        self.present = True
        self.errors, self.log = [], []
        self.power_on()

    def power_on(self):
        self.state, self.app, self.hs, self.wide = IDLE, False, False, False
        self.power_up, self.awake, self.status = 3, False, 0
        self.busy_until = 0

    def get(self, b):
        return self.data.get(b, bytes([b & 0xFF, b >> 8 & 0xFF] * 256))

    def csd(self):
        if self.hc:
            size = self.blocks // 1024 - 1
            return 1 << 126 | 9 << 80 | size << 48 | 1
        mult, size = 7, self.blocks // 512 - 1
        return 9 << 80 | size << 62 | mult << 47 | 1

    def r1(self, now):
        ready = now >= self.busy_until
        s = self.state if ready or self.state != TRAN else PRG
        v = self.status | s << 9 | ready << 8 | self.app << 5
        self.status = 0
        return v

    def command(self, i, arg, now, hz):
        """Returns (kind, response) or None if there is no answer."""
        if not self.present:
            return None
        app, self.app = self.app, False
        self.log.append((("A" if app else "") + str(i), arg))
        if self.state < STBY and hz > 400_000:
            self.errors.append(f"identification at {hz}")
        if hz > (50_000_000 if self.hs else 25_000_000):
            self.errors.append(f"clock too fast {hz}")
        if i == 0:
            self.power_on()
            return "none", 0
        if i == 8:
            return ("r1", arg & 0xFFF) if self.v2 else None
        if i == 55:
            self.app = True
            return "r1", self.r1(now) | 32
        if app and i == 41:
            self.power_up -= 1
            up = self.power_up <= 0
            if up:
                self.state = READY
            hc = self.hc and arg >> 30 & 1
            if self.hc and not hc:
                return "r3", 0xFF8000
            return "r3", 0xFF8000 | up << 31 | hc << 30
        if i == 2 and self.state == READY:
            self.state = IDENT
            return "r2", 0x0353445343363447801234567800A1 << 8 | 1
        if i == 3 and self.state == IDENT:
            self.state = STBY
            return "r1", 0xB368 << 16 | 0x500
        if i == 9 and self.state == STBY and arg >> 16 == 0xB368:
            return "r2", self.csd()
        if i == 7 and arg >> 16 == 0xB368:
            r = self.r1(now)
            self.state = TRAN
            return "r1", r
        if i == 13 and arg >> 16 == 0xB368:
            return "r1", self.r1(now)
        if i == 12 and self.state in (DATA, RCV, TRAN):
            r = self.r1(now)
            if self.state == TRAN:
                self.status |= 1 << 22
                return None
            self.state = TRAN
            return "r1", r
        if self.state != TRAN or now < self.busy_until:
            self.errors.append(f"command {i} in state {self.state}")
            return None
        if app and i == 6:
            self.wide = arg & 3 == 2
            return "r1", self.r1(now)
        if app and i == 23:
            return "r1", self.r1(now)
        if i == 16:
            return "r1", self.r1(now)
        if i in (6, 17, 18, 24, 25):
            return "r1", self.r1(now)
        self.status |= 1 << 22
        return None


class Mmcsd(Device):
    waited = True

    def __init__(self, m, card=None):
        super().__init__(m, 0x01C40000)
        self.card = card
        self.st = 0
        self.fifo, self.dir_write = bytearray(), False
        self.xfer = None
        self.errors, self.bytes = [], 0
        self.flip = None  # Called with (hz), true corrupts the block.
        self.reg[0] = 3
        self.bsydne = True  # Not clear in the manual that it always comes.
        self.gen = 0

    def hz(self):
        r = self.reg.get(4, 0xFF)
        if not r & 0x100:
            return 0
        return 150_000_000 // ((4 if r & 0x200 else 2) * ((r & 0xFF) + 1))

    def _set(self, bits):
        """A transition from 0 to 1 of an enabled bit interrupts."""
        new = bits & ~self.st
        self.st |= bits
        if new & self.reg.get(0x10, 0):
            self.m.aintc.pulse(16)

    def _later(self, cycles, fn):
        """Forgotten if the controller is reset."""
        gen = self.gen
        self.m.after(cycles, lambda: gen == self.gen and fn())

    def _clocks(self, n):
        return n * CPU_HZ / max(self.hz(), 1)

    def read(self, off, size):
        if off == 8:
            self.m.now += 10
            v = self.st | (DRRDY if len(self.fifo) >= 64 and not self.dir_write else 0)
            self.st = 0
            return v
        if off == 0xC:
            return int(self.m.now < self.card.busy_until) if self.card else 0
        if off == 0x24:
            return self.xfer["left"] if self.xfer else 0
        if off == 0x28:
            if len(self.fifo) < 4:
                self.errors.append("FIFO read while empty")
                return 0
            v = int.from_bytes(self.fifo[:4], "little")
            del self.fifo[:4]
            return v
        return super().read(off, size)

    def write(self, off, val, size):
        self.store(off, val, size)
        if off == 0:
            if val & 3:
                self.xfer = None
                self.gen += 1
        elif off == 0x10:
            # Only transitions count, bits already set do not interrupt.
            pass
        elif off == 0x74:
            self.dir_write = bool(val & 2)
            if val & 1:
                self.fifo.clear()
        elif off == 0x2C:
            if len(self.fifo) > 60:
                self.errors.append("FIFO written while full")
            self.fifo += val.to_bytes(4, "little")
        elif off == 0x30:
            self._command(val)

    def _command(self, c):
        if self.reg.get(0, 0) & 2 or not self.hz():
            self.errors.append("command while in reset or without clock")
            return
        i, arg = c & 63, self.reg.get(0x34, 0)
        rsp, now = c >> 9 & 3, self.m.now
        if not self.card:
            r = None
        elif i == 0 and not c & 0x4000 and not self.card.awake:
            self.errors.append("no clock cycles before the first command")
            r = None
        else:
            if i == 0:
                r = self.card.command(i, arg, now, self.hz())
                self.card.awake = True
            else:
                r = self.card.command(i, arg, now, self.hz())
        t = self._clocks(48 + 8 + (136 if rsp == 2 else 48 if rsp else 0))
        if i == 12:
            self.xfer = None
        if r is None:
            self._later(self._clocks(255 + 48), lambda: self._set(TOUTRS))
            return
        kind, v = r
        want = {"none": 0, "r1": 1, "r2": 2, "r3": 3}[kind]
        if want != rsp:
            self.errors.append(f"response type of command {i}")
        self._later(t, lambda: self._respond(kind, v, c, i, arg))

    def _respond(self, kind, v, c, i, arg):
        if kind == "r2":
            for k in range(4):
                self.reg[0x38 + 4 * k] = v >> 32 * k & 0xFFFFFFFF
        elif kind != "none":
            self.reg[0x44] = v & 0xFFFFFFFF
        self._set(RSPDNE)
        if c >> 8 & 1 and self.bsydne:
            wait = max(0, self.card.busy_until - self.m.now)
            self._later(wait + 10, lambda: self._set(BSYDNE))
        if c >> 13 & 1:
            self._start(c, i, arg)

    def _start(self, c, i, arg):
        card, n = self.card, self.reg.get(0x20, 0)
        size = self.reg.get(0x1C, 512)
        width = 4 if self.reg[0] & 4 else 1
        if width == 4 and not card.wide:
            self.errors.append("4 bit bus not enabled in the card")
        if not c >> 16 & 1:
            self.errors.append("transfer without DMA trigger")
        if bool(c >> 11 & 1) != (i in (24, 25)) or self.dir_write != (i in (24, 25)):
            self.errors.append("direction")
        if i == 6:
            blocks = [self._switch(arg)]
        else:
            b = arg if card.hc else arg // 512
            if b + n > card.blocks:
                self.errors.append("out of range")
                return
            if i in (17, 24) and n != 1:
                self.errors.append("single block command with more")
            card.state = RCV if i in (24, 25) else DATA
            blocks = None if i in (24, 25) else [card.get(b + k) for k in range(n)]
        self.xfer = dict(i=i, left=n, size=size, width=width, blocks=blocks,
                         pos=0, at=0 if i == 6 else b)
        x = self.xfer
        if blocks is None:
            self.m.edma.event(17)
            self.m.after(self._clocks(64 * 8 // width), lambda: self._out(x, bytearray()))
        else:
            card.reads += 1
            wait = card.access_us(card.reads) * CPU_HZ // 1_000_000
            self.m.after(self._clocks(64 * 8 // width) + wait, lambda: self._in(x))

    def _switch(self, arg):
        s = bytearray(64)
        s[13] = 3 if self.card.can_hs else 1
        ok = self.card.can_hs and arg & 0xF == 1
        s[16] = 1 if ok else 0xF
        if ok and arg >> 31:
            self.card.hs = True
        return bytes(s)

    def _bad(self):
        h = self.hz()
        return h > self.card.max_hz or bool(self.flip and self.flip(h))

    def _in(self, x):
        if self.xfer is not x:
            return
        if not self.card.present:
            self._set(TOUTRD)
            return
        d = x["blocks"][0][x["pos"] : x["pos"] + 64]
        if len(self.fifo):
            # Controller stops the clock until there is room.
            self.m.after(100, lambda: self._in(x))
            return
        self.fifo += d
        self.bytes += len(d)
        self.m.edma.event(16)
        x["pos"] += 64
        if x["pos"] >= x["size"]:
            x["pos"] = 0
            x["blocks"].pop(0)
            x["left"] -= 1
            if self._bad():
                self._set(CRCRD)
                return
            if not x["left"]:
                if x["i"] == 17:
                    self.card.state = TRAN
                self._set(TRNDNE | DATDNE)
                return
        self.m.after(self._clocks(64 * 8 // x["width"]), lambda: self._in(x))

    def _out(self, x, block):
        if self.xfer is not x:
            return
        if len(self.fifo) < 64:
            self.m.after(100, lambda: self._out(x, block))
            return
        block += self.fifo[:64]
        del self.fifo[:64]
        self.bytes += 64
        self.m.edma.event(17)  # Asks for more, even after the last.
        delay = self._clocks(64 * 8 // x["width"])
        if len(block) >= x["size"]:
            if self._bad():
                self._set(CRCWR)
                return
            self.card.data[x["at"]] = bytes(block)
            x["at"] += 1
            x["left"] -= 1
            block = bytearray()
            if not x["left"]:
                if x["i"] == 24:
                    self.card.state = TRAN
                self.card.writes += 1
                us = self.card.busy_us(self.card.writes)
                self.card.busy_until = self.m.now + us * CPU_HZ // 1_000_000
                self._set(TRNDNE)
                if not (self.card.needs_stop and x["i"] == 25):
                    self._later(us * 100, lambda: self._set(DATDNE))
                return
        self.m.after(delay, lambda: self._out(x, block))
