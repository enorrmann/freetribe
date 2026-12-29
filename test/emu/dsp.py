"""Models of the BF523 as seen by the CPU: boot ROM and Freetribe protocol."""

import struct


class Dsp:
    """SPI slave. Boots from the LDR stream, then answers messages."""

    def __init__(self, m, ldr, cs=1):
        self.m, self.ldr = m, ldr
        self.boot, self.running = bytearray(), False
        self.rx, self.tx = bytearray(), bytearray()
        self.messages, self.params = [], {}
        self.errors, self.boot_format = [], None
        self.busy_until = 0
        m.spi1.slaves[cs] = self.byte
        m.gpio.inputs[(2, 12)] = self.hwait
        m.gpio.on_change[(6, 10)] = self.reset

    def reset(self, level):
        self.running = False
        self.boot.clear()
        self.rx.clear()
        self.tx.clear()

    def hwait(self):
        return self.m.now < self.busy_until

    def byte(self, b, fmt):
        if not self.running:
            self.boot_format = fmt
            if self.hwait():
                self.errors.append(f"byte {len(self.boot)} sent while HWAIT is high")
            self.boot.append(b)
            if len(self.boot) % 16 == 0:
                self.busy_until = self.m.now + 3000
            if len(self.boot) == len(self.ldr):
                self.running = True
                self.m.host.enable()
                self.m.link.start()
                if bytes(self.boot) != self.ldr:
                    self.errors.append("boot stream is not the LDR file")
            return 0
        out = self.tx.pop(0) if self.tx else 0
        self.rx.append(b)
        self._parse()
        return out

    def _parse(self):
        while self.rx:
            if self.rx[0] != 0xF0:
                self.rx.pop(0)
                continue
            if len(self.rx) < 4 or len(self.rx) < 4 + self.rx[3]:
                return
            kind, ident, n = self.rx[1:4]
            body = bytes(self.rx[4 : 4 + n])
            del self.rx[: 4 + n]
            self.messages.append((kind, ident, body))
            self._handle(kind, ident, body)

    def send(self, kind, ident, body=b""):
        self.tx += bytes([0xF0, kind, ident, len(body)]) + body

    def _handle(self, kind, ident, body):
        if (kind, ident) == (1, 0):
            self.send(1, 1)
        elif (kind, ident) == (1, 2):
            self.send(1, 4, bytes(6))
        elif (kind, ident) == (1, 5):
            self.send(1, 6, struct.pack("<II", 172032, 50000))
        elif (kind, ident) == (1, 7):
            self.send(1, 8, struct.pack("<I", self.m.link.STATUS))
        elif (kind, ident) == (0, 1):
            mod, par, val = struct.unpack("<HHi", body)
            self.params[(mod, par)] = val
        elif (kind, ident) == (0, 0):
            mod, par = struct.unpack("<HH", body)
            self.send(0, 2, body + struct.pack("<i", self.params.get((mod, par), 0)))
