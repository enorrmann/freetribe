"""Serial NOR flash, the commands used by the kernel."""


class Flash:
    def __init__(self, m, size=0x800000, cs=0):
        self.m = m
        self.data = bytearray(b"\xff" * size)
        self.status, self.busy_until = 0, 0
        self.cmd, self.errors, self.erased = bytearray(), [], []
        self.page = bytearray()
        m.spi1.slaves[cs] = self.byte
        m.spi1.on_select[cs] = self.select

    def busy(self):
        return self.m.now < self.busy_until

    def _st(self):
        if not self.busy() and self.status & 1:
            self.status = 0
        return self.status

    def select(self, on):
        if on:
            self.cmd.clear()
            self.page.clear()
            return
        if not self.cmd:
            return
        op, args = self.cmd[0], self.cmd[1:]
        self._st()
        if op == 0x06:
            self.status |= 2
        elif op in (0x20, 0x02):
            if not self.status & 2 or self.busy():
                self.errors.append(f"{op:#x} without write enable")
                return
            a = int.from_bytes(args[:3], "big")
            if op == 0x20:
                self.data[a & ~0xFFF : (a & ~0xFFF) + 0x1000] = b"\xff" * 0x1000
                self.erased.append(a)
                self.busy_until = self.m.now + 300_000
            else:
                for i, b in enumerate(self.page):
                    k = a & ~0xFF | (a + i) & 0xFF
                    self.data[k] &= b
                self.busy_until = self.m.now + 30_000
            self.status = 3

    def byte(self, b, fmt):
        n = len(self.cmd)
        op = self.cmd[0] if n else b
        if n == 0 or (op in (0x02, 0x03, 0x20) and n < 4):
            if n == 0 and self.busy() and b not in (0x05, 0x2B):
                self.errors.append(f"command {b:#x} while busy")
            self.cmd.append(b)
            return 0
        if op == 0x05:
            return self._st()
        if op == 0x9F:
            self.cmd.append(b)
            return (0xC2, 0x20, len(self.data).bit_length() - 1)[(n - 1) % 3]
        if op == 0x02:
            self.page.append(b)
        if op == 0x03:
            a = int.from_bytes(self.cmd[1:4], "big")
            self.cmd[1:4] = ((a + 1) & 0xFFFFFF).to_bytes(3, "big")
            return self.data[a % len(self.data)]
        return 0
