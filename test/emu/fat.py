"""Small FAT reader and writer, independent from the one in the firmware."""

import struct


class Fat:
    def __init__(self, img):
        self.d = d = bytearray(img)
        self.bps, self.spc, self.rsv, self.nf, self.root_n = struct.unpack_from("<HBHBH", d, 11)
        f16 = struct.unpack_from("<H", d, 22)[0]
        self.f32 = f16 == 0
        self.fsz = f16 or struct.unpack_from("<I", d, 36)[0]
        self.fat = self.rsv * self.bps
        self.root = self.fat + self.nf * self.fsz * self.bps
        self.heap = self.root + self.root_n * 32
        self.size = self.spc * self.bps
        self.root_c = struct.unpack_from("<I", d, 44)[0] if self.f32 else 0

    def next(self, c, v=None):
        w, f = (4, "<I") if self.f32 else (2, "<H")
        if v is not None:
            for k in range(self.nf):
                struct.pack_into(f, self.d, self.fat + k * self.fsz * self.bps + w * c, v)
        return struct.unpack_from(f, self.d, self.fat + w * c)[0] & 0x0FFFFFFF

    def at(self, c):
        return self.heap + (c - 2) * self.size

    def chain(self, c):
        end = 0x0FFFFFF8 if self.f32 else 0xFFF8
        while 2 <= c < end:
            yield c
            c = self.next(c)

    def entries(self, c=None):
        """Yields (long or short name, first cluster, size, offset)."""
        c = self.root_c if c is None else c
        areas = [(self.at(k), self.size) for k in self.chain(c)] if c else [
            (self.root, self.root_n * 32)]
        name = ""
        for a, n in areas:
            for o in range(a, a + n, 32):
                e = self.d[o : o + 32]
                if e[0] == 0:
                    return
                if e[0] == 0xE5:
                    name = ""
                elif e[11] == 0x0F:
                    name = (e[1:11] + e[14:26] + e[28:32]).decode("utf-16le") + name
                else:
                    long = name.split("\0")[0]
                    short = e[:8].decode("latin1").rstrip()
                    ext = e[8:11].decode("latin1").rstrip()
                    # Short names in lower case only have a mark.
                    short = short.lower() if e[12] & 0x08 else short
                    ext = ext.lower() if e[12] & 0x10 else ext
                    first = struct.unpack_from("<H", e, 20)[0] << 16 | struct.unpack_from("<H", e, 26)[0]
                    yield long or short + (ext and "." + ext), first, struct.unpack_from("<I", e, 28)[0], o
                    name = ""

    def read(self, name):
        for n, c, size, _ in self.entries():
            if n == name:
                d = b"".join(self.d[self.at(k) : self.at(k) + self.size] for k in self.chain(c))
                return bytes(d[:size])
        raise KeyError(name)

    def add(self, short, data):
        """Fragmented on purpose: uses one cluster of every two."""
        n = -(-len(data) // self.size)
        c = [10 + 2 * k for k in range(n)]
        assert not any(self.next(k) for k in c)
        for i, k in enumerate(c):
            self.next(k, c[i + 1] if i + 1 < n else 0x0FFFFFFF if self.f32 else 0xFFFF)
            part = data[i * self.size : (i + 1) * self.size]
            self.d[self.at(k) : self.at(k) + len(part)] = part
        if self.f32:  # Free clusters, in the information sector.
            info = struct.unpack_from("<H", self.d, 48)[0] * self.bps + 488
            free = struct.unpack_from("<I", self.d, info)[0]
            struct.pack_into("<I", self.d, info, free - n)
        base = self.at(self.root_c) if self.f32 else self.root
        o = next(o for o in range(base, base + 512, 32) if self.d[o] == 0)
        self.d[o : o + 32] = (short.encode() + b"\x20" + bytes(8)
                              + struct.pack("<H", c[0] >> 16) + bytes(4)
                              + struct.pack("<HI", c[0] & 0xFFFF, len(data)))
