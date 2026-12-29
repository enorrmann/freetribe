"""Host DMA Port of the BF523 and the audio rings behind it."""

import struct

from .machine import Device

READY, FULL, EMPTY, COMPLETE, ALLOW, DIR, DONE = 1, 2, 4, 8, 0x80, 0x100, 0x8000
BLOCK = 100_000  # 16 frames at 48 kHz, in cycles of the CPU.


class HostPort(Device):
    """Strict: anything the manual does not allow is recorded as an error."""

    DEPTH = 16

    def __init__(self, m, drain=60, isr=300):
        super().__init__(m, 0x60000000)
        self.mem = {}
        self.drain, self.isr = drain, isr
        self.enabled = False
        self.status = 0
        self.errors, self.units = [], []
        self.reset()

    def reset(self):
        self.status = COMPLETE | EMPTY | (ALLOW if self.enabled else 0)
        self.cfg, self.fifo = [], []
        self.left, self.writing = 0, False

    def enable(self, on=True):
        self.enabled = on
        self.reset()

    def poke(self, a, data):
        for i, b in enumerate(data):
            self.mem[a + i] = b

    def peek(self, a, n):
        return bytes(self.mem.get(a + i, 0) for i in range(n))

    def read(self, off, size):
        self.m.now += 15
        self.m._run_events()
        assert size == 2, "host port is 16 bits wide"
        if off == 2:
            return self.status if self.enabled else 0xFFFF
        if off != 0:
            self.errors.append(f"read at offset {off}")
            return 0
        if self.writing or not self.fifo:
            self.errors.append("read with nothing in the FIFO")
            return 0xDEAD
        self.status &= ~FULL
        v = self.fifo.pop(0)
        if not self.fifo:
            self.status |= EMPTY
            if self.left:
                self.m.after(self.drain, self._fill)
            else:
                self.m.after(self.isr, self._complete)
        return v

    def write(self, off, val, size):
        self.m.now += 15
        self.m._run_events()
        assert size == 2, "host port is 16 bits wide"
        if off == 2:
            self._configure(val)
        elif off != 0:
            self.errors.append(f"write at offset {off}")
        elif not self.writing or not self.status & READY or not self.left:
            self.errors.append("write without a transfer")
        elif len(self.fifo) >= self.DEPTH:
            self.errors.append("FIFO overflow")
        else:
            self.fifo.append(val)
            self.left -= 1
            self.status &= ~EMPTY
            if len(self.fifo) == self.DEPTH:
                self.status |= FULL
            if len(self.fifo) == self.DEPTH or not self.left:
                self.m.after(self.drain, self._drain)

    def _configure(self, val):
        if not self.status & ALLOW:
            self.errors.append("configuration not allowed")
            return
        self.cfg.append(val)
        if len(self.cfg) < 7:
            return
        c, lo, hi, x, xm, y, ym = self.cfg
        self.cfg = []
        if not self.status & COMPLETE:
            self.errors.append("configured before the previous one ended")
        if x % self.DEPTH or xm != 2 or c not in (0xA9, 0xAB):
            self.errors.append(f"bad configuration {c:#x} {x} {xm}")
        self.units.append((c, hi << 16 | lo, x))
        self.status = self.status & ~(ALLOW | COMPLETE | DIR) | READY
        self.addr, self.left = hi << 16 | lo, x
        self.writing = bool(c & 2)
        if self.writing:
            self.status |= DIR
        else:
            self.m.after(self.drain, self._fill)
        self.m.after(20, self._allow)

    def _allow(self):
        self.status |= ALLOW

    def _drain(self):
        self.poke(self.addr, b"".join(struct.pack("<H", v) for v in self.fifo))
        self.addr += 2 * len(self.fifo)
        self.fifo = []
        self.status = self.status & ~FULL | EMPTY
        if not self.left:
            self.m.after(self.isr, self._complete)

    def _fill(self):
        d = self.peek(self.addr, 2 * self.DEPTH)
        self.fifo = list(struct.unpack("<16H", d))
        self.addr += 2 * self.DEPTH
        self.left -= self.DEPTH
        # As the device does: one word is at the output, so it is only full if
        # there is another one to take its place.
        self.status = self.status & ~EMPTY | (FULL if self.left else DONE)

    def _complete(self):
        """Interrupt handler of the DSP."""
        self.status = self.status & ~(READY | DONE) | COMPLETE


class AudioLink:
    """Same behaviour as dsp/src/kernel/service/svc_audio_link.c."""

    STATUS, CONTROL, PLAY, CAPTURE = 0xFF900800, 0xFF900840, 0xFF901000, 0xFF902000
    N = 512

    def __init__(self, m, port, ppm=0):
        self.m, self.port = m, port
        self.play_read = self.capture_write = self.under = self.blocks = 0
        self.played, self.sent = [], 0
        self.gaps = self.missing = 0  # Blocks missing between others.
        self.period = BLOCK * (1 - ppm / 1e6)
        self.next = 0
        self.signal = lambda k: (k, -k)  # Recorded by the CPU.
        self._publish()

    def start(self):
        self.next = self.m.now + self.period
        self.m.at(self.next, self._block)

    def _publish(self):
        self.port.poke(self.STATUS, struct.pack(
            "<8H4I", 0x4C41, 1, self.N, self.blocks & 0xFFFF, self.play_read,
            self.capture_write, self.under & 0xFFFF, 0,
            self.PLAY, self.CAPTURE, self.CONTROL, 0))

    def _block(self):
        flags, write = struct.unpack("<2H", self.port.peek(self.CONTROL, 4))
        self.blocks += 1
        if flags & 2:
            a = self.CAPTURE + (self.capture_write % self.N) * 8
            v = range(self.sent, self.sent + 16)
            self.port.poke(a, b"".join(struct.pack("<ii", *self.signal(k)) for k in v))
            self.sent += 16
            self.capture_write = self.capture_write + 16 & 0xFFFF
        if flags & 1:
            n = write - self.play_read & 0xFFFF
            if 16 <= n <= self.N:
                a = self.PLAY + (self.play_read % self.N) * 8
                self.played += struct.iter_unpack("<ii", self.port.peek(a, 128))
                self.play_read = self.play_read + 16 & 0xFFFF
                self.gaps += self.missing
                self.missing = 0
            else:
                self.under += 1
                self.missing += 1
        else:
            self.missing = 0
        self._publish()
        self.next += self.period
        self.m.at(self.next, self._block)
