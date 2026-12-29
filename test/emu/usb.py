"""USB0 of the AM1802 as a device (spruh84c, chapter 25), and a computer."""

import random
import struct

from .machine import CPU_HZ, Device

MS = CPU_HZ // 1000
US = MS // 1000

SUSPEND, RESUME, RESET, SOF = (1 << k for k in range(16, 20))

# CSR0
RXRDY, TXRDY, SENTSTALL, DATAEND, SETUPEND, SENDSTALL, SERV_RX, SERV_END = (
    1 << k for k in range(8))


class Endpoint:
    """One direction of an isochronous endpoint."""

    def __init__(self, name, tx):
        self.name, self.tx = name, tx
        self.size = self.addr = self.code = self.mode = 0
        self.clear()

    def clear(self):
        self.packets, self.open, self.bad = [], bytearray(), 0

    def slots(self):
        return 2 if self.code & 0x10 else 1

    def room(self):
        return 8 << (self.code & 15)

    def span(self):
        return range(8 * self.addr, 8 * self.addr + self.room() * self.slots())


class Usb(Device):
    """Strict: what the manual does not allow is recorded as an error."""

    def __init__(self, m):
        super().__init__(m, 0x01E00000)
        self.errors = []
        self.on_connect = lambda: None
        self.restart()

    def restart(self):
        self.reg = {}
        self.src = self.mask = 0
        self.armed = True
        self.core = {0x01: 0x20, 0x0B: 0x06}
        self.busy = 3
        self.bus_reset()

    def bus_reset(self):
        self.faddr = self.index = 0
        self.intrtxe, self.intrrxe = 0x1F, 0x1E
        self.tx = {n: Endpoint(f"EP{n} IN", True) for n in range(1, 5)}
        self.rx = {n: Endpoint(f"EP{n} OUT", False) for n in range(1, 5)}
        self.setup_data, self.in_data = bytearray(), bytearray()
        self.csr0, self.phase = 0, "idle"

    # Interrupts.

    def event(self, bits):
        self.src |= bits
        self._request()

    def _request(self):
        if self.armed and self.src & self.mask:
            self.armed = False
            self.m.aintc.pulse(58)

    def bus(self, bit):
        if self.core.get(0x0B, 0) & bit >> 16:
            self.event(bit)

    def _ep0(self):
        if self.intrtxe & 1:
            self.event(1)

    # Registers.

    def read(self, off, size):
        self.m.now += 12
        if off < 0x400:
            assert size == 4, "wrapper registers have 32 bits"
            if off == 0x04 and self.busy:
                self.busy -= 1
                return 1
            return {0x20: self.src, 0x2C: self.mask, 0x30: self.mask,
                    0x38: self.src & self.mask}.get(off, self.reg.get(off, 0))
        o = off - 0x400
        if 0x20 <= o < 0x34:
            return self._fifo_read((o - 0x20) >> 2, size)
        if o in (0x02, 0x03, 0x04, 0x05, 0x0A):
            self.errors.append(f"interrupt register {o:#x} of the core was read")
            return 0
        if o >= 0x100:
            n, r = (o - 0x100) >> 4, o & 15
            if n == 0:
                return {2: self.csr0, 8: len(self.setup_data)}[r]
            t, x = self.tx[n], self.rx[n]
            if r == 2:
                return (t.mode | t.bad | (len(t.packets) >= t.slots())
                        | 2 * bool(t.packets or t.open))
            if r == 6:
                return x.mode | x.bad | bool(x.packets) | 2 * (
                    len(x.packets) >= x.slots())
            if r == 8:
                return len(x.packets[0]) if x.packets else 0
            return {0: t.size, 4: x.size}[r]
        return {0: self.faddr, 0x0E: self.index}.get(o, self.core.get(o, 0))

    def write(self, off, val, size):
        self.m.now += 6
        if off < 0x400:
            assert size == 4, "wrapper registers have 32 bits"
            if off == 0x04 and val & 1:
                self.restart()
            elif off == 0x28:
                self.src &= ~val
            elif off == 0x30:
                self.mask |= val
                self._request()
            elif off == 0x34:
                self.mask &= ~val
            elif off == 0x3C:
                self.armed = True
                self._request()
            else:
                self.reg[off] = val
            return
        o = off - 0x400
        if 0x20 <= o < 0x34:
            return self._fifo_write((o - 0x20) >> 2, val, size)
        if o >= 0x100:
            return self._csr((o - 0x100) >> 4, o & 15, val, size)
        if o == 0:
            self.faddr = val
        elif o == 0x0E:
            self.index = val
        elif o == 6:
            self.intrtxe = val
        elif o == 8:
            self.intrrxe = val
        elif o in (0x62, 0x63):
            (self.rx if o & 1 else self.tx)[self.index].code = val
        elif o in (0x64, 0x66):
            assert size == 2
            (self.rx if o & 2 else self.tx)[self.index].addr = val
        else:
            assert o in (0x01, 0x0B), f"register {o:#x} is not in the model"
            old = self.core.get(o, 0)
            self.core[o] = val
            if o == 1 and (old ^ val) & 0x40:
                self.on_connect()

    def connected(self):
        return bool(self.core[1] & 0x40)

    def _csr(self, n, r, val, size):
        assert size == 2, "control registers have 16 bits"
        if n == 0:
            assert r == 2
            return self._csr0(val)
        t, x = self.tx[n], self.rx[n]
        if r == 0:
            t.size = val
        elif r == 4:
            x.size = val
        elif r == 2:
            t.mode, t.bad = val & 0xF000, val & t.bad
            if val & 8:
                # Only if the bit is set, by us or because there is no room.
                if val & 1 or len(t.packets) >= t.slots():
                    if t.open:
                        t.open = bytearray()
                    elif t.packets:
                        t.packets.pop(0)
            elif val & 1:
                if len(t.packets) >= t.slots():
                    self.errors.append(f"{t.name}: no room for a packet")
                elif len(t.open) > min(t.size, t.room()):
                    self.errors.append(f"{t.name}: packet of {len(t.open)}")
                else:
                    wait = 1 if self.core[1] & 0x80 else 0
                    t.packets.append((self.frame() + wait, bytes(t.open)))
                t.open = bytearray()
        elif r == 6:
            x.mode, x.bad = val & 0xF000, val & x.bad
            if val & 0x10:
                if x.packets:
                    x.packets.pop(0)
            elif not val & 1 and x.packets:
                if x.packets[0]:
                    self.errors.append(f"{x.name}: {len(x.packets[0])} bytes not read")
                x.packets.pop(0)

    def frame(self):
        return self.core.get("frame", 0)

    def _csr0(self, val):
        self.csr0 &= ~(SENTSTALL & ~val)
        if val & SERV_END:
            self.csr0 &= ~SETUPEND
        if val & SERV_RX:
            if self.setup_data:
                self.errors.append("EP0: request not read")
            self.csr0 &= ~RXRDY
            if val & SENDSTALL:
                self.phase = "stall"
            elif val & DATAEND:
                self.phase = "done"
            else:
                self.phase = "in"
        if val & TXRDY:
            if self.phase != "in" or self.csr0 & TXRDY:
                self.errors.append(f"EP0: packet in phase {self.phase}")
            if len(self.in_data) > 64:
                self.errors.append("EP0: packet too long")
            self.csr0 |= TXRDY | val & DATAEND

    def _fifo_read(self, n, size):
        if n == 0:
            b = self.setup_data
        else:
            p = self.rx[n].packets
            b = p[0] if p else b""
        if len(b) < size:
            self.errors.append(f"EP{n}: read with an empty FIFO")
            return 0
        v = int.from_bytes(b[:size], "little")
        del b[:size]
        return v

    def _fifo_write(self, n, val, size):
        d = (val & (1 << 8 * size) - 1).to_bytes(size, "little")
        if n == 0:
            self.in_data += d
        else:
            t = self.tx[n]
            if len(t.packets) >= t.slots():
                self.errors.append(f"{t.name}: written while full")
            t.open += d

    # From the bus.

    def sof(self, number):
        self.core["frame"] = number
        self.bus(SOF)

    def reset(self):
        self.bus_reset()
        self.bus(RESET)

    def setup(self, addr, data):
        if addr != self.faddr:
            return None
        if self.phase != "idle":
            self.csr0 |= SETUPEND
        self.csr0 = self.csr0 & ~(TXRDY | DATAEND) | RXRDY
        self.phase = "setup"
        self.in_data = bytearray()
        self.setup_data = bytearray(data)
        self._ep0()
        return True

    def control_in(self, addr):
        """Bytes, None without an answer, or what is said instead."""
        if addr != self.faddr:
            return None
        if self.phase == "stall":
            self.csr0 |= SENTSTALL
            self.phase = "idle"
            self._ep0()
            return "STALL"
        if self.phase == "done":
            self.phase = "idle"
            self._ep0()
            return b""
        if not self.csr0 & TXRDY:
            return "NAK"
        d, self.in_data = bytes(self.in_data), bytearray()
        if self.csr0 & DATAEND:
            self.phase = "status"
        self.csr0 &= ~(TXRDY | DATAEND)
        self._ep0()
        return d

    def control_status(self, addr):
        """Host ends a request with data."""
        if addr != self.faddr:
            return None
        if self.phase == "stall":
            return self.control_in(addr)
        if self.phase != "status":
            self.csr0 = self.csr0 & ~(TXRDY | DATAEND) | SETUPEND
            self.in_data = bytearray()
        self.phase = "idle"
        self._ep0()
        return True

    def _check(self, e):
        want = 0x6000 if e.tx else 0x4000
        if e.mode != want or not e.size:
            self.errors.append(f"{e.name}: not configured, {e.mode:#x}")
        if e.size > e.room():
            self.errors.append(f"{e.name}: FIFO is short")

    def memory(self):
        """Places of the FIFO, each byte belongs to one endpoint."""
        used = set(range(64))
        for e in (*self.tx.values(), *self.rx.values()):
            if e.size:
                s = set(e.span())
                assert not used & s and max(s) < 4096, f"{e.name} overlaps"
                used |= s
        return len(used)

    def iso_out(self, n, data):
        x = self.rx[n]
        self._check(x)
        if len(x.packets) >= x.slots():
            x.bad |= 4
            return False
        x.packets.append(bytearray(data))
        return True

    def iso_in(self, n):
        t = self.tx[n]
        self._check(t)
        if not t.packets or t.packets[0][0] > self.frame():
            t.bad |= 4
            return None
        return t.packets.pop(0)[1]


class Computer:
    """Finds the device and plays or records, with its own clock."""

    def __init__(self, m, ppm=0, seed=1, feedback=True):
        self.m, self.dev = m, m.usb
        self.random = random.Random(seed)
        self.frame_time = MS * (1 - ppm / 1e6)
        self.feedback = feedback
        self.feedback_frames = 8  # Between reads.
        self.feedback_delay = 10  # Frames that were already queued.
        self.addr, self.number = 0, 0
        self.running = False  # Frames are being sent.
        self.stream = 0
        self.play = self.record = False
        self.pause = False
        self.sent = 0
        self.packets, self.rates, self.missing = [], [], 0
        self.errors = []
        self.source = lambda k: (k, ~k)
        self._start_rate()
        self.next = 0

    def _start_rate(self):
        self.rate, self.acc, self.queue = 48 << 14, 0, []

    # Time.

    def spawn(self, gen):
        """Run a generator, which yields how many us to wait."""
        def step():
            t = next(gen, None)
            if t is not None:
                self.m.after(t * US, step)
        self.m.after(1, step)

    def do(self, gen, ms=3000):
        """Run it to the end, with the kernel working. Returns its result."""
        out = []

        def run():
            out.append((yield from gen))

        self.spawn(run())
        end = self.m.now + ms * MS
        while not out:
            assert self.m.now < end, "request does not end"
            self.m.call("test_run", 1)
        return out[0]

    # Bus.

    def start_frames(self):
        self.stream += 1
        self.running = True
        self.next = self.m.now + self.frame_time
        self.m.at(self.next, lambda g=self.stream: self._sof(g))

    def suspend(self):
        """Also what the device sees when the cable is removed."""
        self.running = False
        self.stream += 1
        self.m.after(3 * MS, lambda: self.dev.bus(SUSPEND))

    def resume(self):
        self.dev.bus(RESUME)
        self.start_frames()

    def _sof(self, g):
        if g != self.stream:
            return
        self.number = self.number + 1
        if not self.dev.connected():
            self.running = False
            return
        self.dev.sof(self.number)
        if self.play or self.record:
            # In any order and place.
            r = self.random
            t = r.randrange(5, 60)
            if r.random() < 0.3:
                t += r.randrange(0, 400)
            if self.play:
                self.m.after((t + 200) * US, lambda: self._out(g))
                t += 210
            if self.play and self.number % self.feedback_frames == 0:
                self.m.after((t + 5) * US, lambda: self._feedback(g))
            if self.record:
                self.m.after((t + 10) * US, lambda: self._in(g))
        self.next += self.frame_time
        self.m.at(self.next, lambda: self._sof(g))

    def _out(self, g):
        if g != self.stream or not self.play or self.pause:
            return
        while self.queue and self.queue[0][0] <= self.number:
            self.rate = self.queue.pop(0)[1]
        self.acc += self.rate if self.feedback else 48 << 14
        n, self.acc = self.acc >> 14, self.acc & 0x3FFF
        d = b"".join(
            (v & 0xFFFFFF).to_bytes(3, "little")
            for k in range(self.sent, self.sent + n) for v in self.source(k))
        if not self.dev.iso_out(1, d):
            self.errors.append(f"packet {self.number} was lost")
        self.sent += n

    def _feedback(self, g):
        if g != self.stream or not self.play:
            return
        d = self.dev.iso_in(1)
        if d is None:
            return
        if len(d) != 3:
            self.errors.append(f"feedback of {len(d)} bytes")
            return
        v = int.from_bytes(d, "little")
        self.rates.append(v)
        self.queue.append((self.number + self.feedback_delay, v))

    def _in(self, g):
        if g != self.stream or not self.record:
            return
        d = self.dev.iso_in(2)
        if d is None:
            self.missing += 1
            return
        self.packets.append(d)

    # Requests.

    def control(self, kind, request, value=0, index=0, length=0, stop=None):
        """Bytes received, or "STALL". Leaves after `stop` packets."""
        packet = struct.pack("<BBHHH", kind, request, value, index, length)
        if not self.dev.setup(self.addr, packet):
            return "SILENCE"
        yield 20
        data = b""
        waits = 0
        while True:
            r = self.dev.control_in(self.addr)
            if r in ("STALL", None):
                return r or "SILENCE"
            if r == "NAK":
                waits += 1
                if waits > 5000:
                    return "TIMEOUT"
                yield 50
                continue
            if not kind & 0x80 or not length:
                return r
            data += r
            yield 50
            stop = stop - 1 if stop else None
            if stop == 0:
                return data  # Next request comes without ending this one.
            if len(r) < 64 or len(data) >= length:
                break
        if len(data) > length:
            self.errors.append("more data than requested")
        r = self.dev.control_status(self.addr)
        yield 20
        return data if r is True else r

    def descriptor(self, kind, index=0, length=255, language=0, **kw):
        return self.control(0x80, 6, kind << 8 | index, language, length, **kw)

    def reset(self):
        self.running = False
        self.stream += 1
        self.play = self.record = False
        self.addr = 0
        yield 3000
        self.dev.reset()
        yield 3000
        self.start_frames()
        yield 3000

    def find(self, address=5):
        """What Linux does. Returns descriptors of device and configuration."""
        while not self.dev.connected():
            yield 100
        assert not self.dev.core[1] & 0x20, "asks for 480 Mbit/s"
        yield from self.reset()
        first = yield from self.descriptor(1, length=64)
        yield from self.reset()
        assert (yield from self.control(0, 5, address)) == b""
        yield 2000
        self.addr = address
        device = yield from self.descriptor(1, length=18)
        assert device == first and len(device) == 18, (first, device)
        head = yield from self.descriptor(2, length=9)
        total = head[2] | head[3] << 8
        config = yield from self.descriptor(2, length=total)
        assert len(config) == total and config[:9] == head
        assert (yield from self.control(0, 9, 1)) == b""
        yield 1000
        return device, config

    def text(self, index):
        d = yield from self.descriptor(3, index, language=0x409)
        assert d[0] == len(d) and d[1] == 3, d
        return d[2:].decode("utf-16-le")

    def use(self, play=None, record=None):
        """Select what to do, None is no change."""
        for number, on in ((1, play), (2, record)):
            if on is None:
                continue
            if not on:
                self._set(number, False)
            r = yield from self.control(1, 11, int(on), number)
            assert r == b"", r
            if on:
                if number == 1:
                    self._start_rate()
                yield 500
                self._set(number, True)

    def _set(self, number, on):
        if number == 1:
            self.play = on
        else:
            self.record = on

    def recorded(self):
        """Frames of all packets."""
        out = []
        for p in self.packets:
            assert len(p) % 6 == 0 and 47 <= len(p) // 6 <= 49, len(p)
            v = [int.from_bytes(p[k : k + 3], "little", signed=True)
                 for k in range(0, len(p), 3)]
            out += zip(v[::2], v[1::2])
        return out
