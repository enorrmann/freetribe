"""Kernel drivers called one by one, on a machine that has started."""

import os
import random
import struct
import sys
import traceback

from emu.cache import Cache
from emu.fat import Fat
from emu.flash import Flash
from emu.machine import CPU_HZ
from emu.sd import Card
from test_boot import boot
from test_rtos import *

BUF = "g_test_buffer"


def started(elf, ldr):
    m = boot(elf, ldr)
    m.elf, m.ldr = elf, ldr
    m.flash = Flash(m)
    runs = m.sym("g_app_runs")
    assert m.run(4000, lambda: m.u32(runs) > 3 and m.in_main()), m.where()
    return m


def test_boot(m):
    assert not m.dsp.errors and not m.spi1.errors, m.dsp.errors + m.spi1.errors
    assert (1, 0, b"") in m.dsp.messages
    # 150 MHz / 25, BF523 boot ROM accepts up to 7.68 MHz.
    assert m.dsp.boot_format >> 8 & 0xFF == 24


def test_timers(m):
    a = m.call("systick_get")
    m.call("clock_init")
    n = m.irq_count.get(21, 0)
    m.call("delay_block_us", 20000)
    # 1 ms and 500 us, neither replaces the other.
    assert 19 <= m.call("systick_get") - a <= 21
    assert 39 <= m.call("clock_get") <= 41, m.call("clock_get")
    assert m.irq_count[21] - n >= 19


def test_flash(m):
    rnd = random.Random(1)
    b = m.sym(BUF)
    f = m.flash
    f.data[:] = rnd.randbytes(len(f.data))
    assert m.call("flash_id") == 0xC22016

    assert m.call("flash_read", 0x1234, b, 700) == 0
    assert m.mem(b, 700) == f.data[0x1234 : 0x1234 + 700]

    for a, n in ((0x5010, 100), (0x7F80, 0x1200), (0x9000, 0x1000), (0xAFFF, 2)):
        want = bytearray(f.data)
        d = rnd.randbytes(n)
        want[a : a + n] = d
        m.uc.mem_write(b, d)
        assert m.call("flash_write", a, b, n, ms=5000) == 0
        assert f.data == want, hex(a)
        assert m.call("flash_verify", a, b, n) == 1
        m.uc.mem_write(b + n - 1, bytes([d[-1] ^ 1]))
        assert m.call("flash_verify", a, b, n) == 0

    for a, n in ((0x5010, 100), (0x7F80, 0x1200), (0x9000, 0x1000)):
        want = bytearray(f.data)
        want[a : a + n] = b"\xff" * n
        f.erased.clear()
        assert m.call("flash_erase", a, n, ms=5000) == 0
        assert f.data == want, hex(a)
        assert len(f.erased) == ((a + n - 1) >> 12) - (a >> 12) + 1

    assert not f.errors, f.errors[:3]


def test_flash_dsp(m):
    """Messages queued while the flash owns the bus arrive complete."""
    n = len(m.dsp.messages)
    m.call("dev_dsp_spi_acquire")
    for v in range(4):
        m.call("ft_set_module_param", 0, 7, v)
    assert len(m.dsp.messages) == n
    assert m.call("dev_dsp_spi_tx_free") == 0x1000 - 48
    m.call("dev_dsp_spi_release")
    m.call("delay_block_us", 3000)
    assert [x[2][4] for x in m.dsp.messages[n:]] == [0, 1, 2, 3]
    assert not m.dsp.errors and not m.spi1.errors


def test_edma(m):
    rnd = random.Random(2)
    b = m.sym(BUF)
    for n in (32, 4096, 0xFFE0, 0x3FFE0):
        d = rnd.randbytes(n)
        m.uc.mem_write(b, d)
        m.uc.mem_write(b + 0x40000, bytes(n + 32))
        c = m.u32(m.sym("g_copies"))
        assert m.call("test_copy", b + 0x40000, b, n) == 0
        m.call("delay_block_us", 100)
        assert m.u32(m.sym("g_copies")) == c + 1
        assert m.u32(m.sym("g_copy_status")) == 0
        assert m.mem(b + 0x40000, n + 32) == d + bytes(32)
    # Lines are shared with other variables if not aligned.
    for a in ((b + 4, b, 32), (b, b + 4, 32), (b, b + 64, 33), (b, b + 64, 0)):
        assert m.call("test_copy", *a) != 0
    assert not m.edma.emr


def test_host_port(m):
    rnd = random.Random(3)
    b, h = m.sym(BUF), m.host
    m.call("dev_dsp_host_init")
    assert m.emifa.reg[0x10] == 0x00200101
    assert m.call("dev_dsp_host_ready") == 1
    # Slow DSP, so flags of one transfer are still there for the next.
    for h.drain, h.isr in ((60, 300), (2000, 9000), (5, 5)):
        for n in (32, 384, 4096):
            d = rnd.randbytes(n)
            m.uc.mem_write(b, d)
            m.uc.mem_write(b + 0x10000, bytes(n))
            assert m.call("dev_dsp_host_write", 0x00100000, b, n) == 0
            assert m.call("dev_dsp_host_read", 0x00100000, b + 0x10000, n) == 0
            assert m.mem(b + 0x10000, n) == d
    assert not h.errors, h.errors[:3]
    assert m.call("dev_dsp_host_write", 0x00100000, b, 34) != 0
    # DSP in reset, must give up and not hang.
    h.enable(False)
    assert m.call("dev_dsp_host_ready") == 0
    assert m.call("dev_dsp_host_read", 0x00100000, b, 32, ms=20) != 0
    assert m.call("dev_dsp_host_errors") == 1
    h.enable()
    h.drain, h.isr = 60, 300


def _opened(m):
    end = m.now + 100 * 300_000
    while m.call("svc_audio_link_open") != 0:
        assert m.now < end, "audio link does not open"
        m.call("svc_dsp_task")


def test_audio_link(m):
    import struct

    b, k = m.sym(BUF), m.link
    _opened(m)
    got, sent = [], 0
    for ms in range(400):
        m.call("delay_block_us", 700 if ms % 7 else 2800)
        assert m.call("svc_audio_link_update") == 0
        lvl = m.call("svc_audio_link_play_level")
        n = max(0, 256 - lvl)
        d = b"".join(struct.pack("<ii", v, ~v) for v in range(sent, sent + n))
        m.uc.mem_write(b, d)
        sent += m.call("svc_audio_link_play", b, n)
        if ms == 0:
            assert m.call("svc_audio_link_enable", 3) == 0
        n = m.call("svc_audio_link_capture", b, 512)
        got += struct.iter_unpack("<ii", m.mem(b, 8 * n))
    assert len(k.played) > 20000 and len(got) > 20000, (len(k.played), len(got))
    assert k.played == [(v, ~v) for v in range(len(k.played))]
    assert got == [(v, -v) for v in range(got[0][0], got[0][0] + len(got))]
    assert k.under == 0 and not m.host.errors, (k.under, m.host.errors[:3])
    # Too late: continue with recent audio, without mixing old and new.
    m.call("delay_block_us", 20000)
    m.call("svc_audio_link_update")
    n = m.call("svc_audio_link_capture", b, 512)
    late = list(struct.iter_unpack("<ii", m.mem(b, 8 * n)))
    assert n >= 128 and late == [(v, -v) for v in range(late[0][0], late[0][0] + n)]
    assert k.sent - late[-1][0] < 64
    assert m.call("svc_audio_link_enable", 0) == 0


def _sd(m, **kw):
    """Insert a card and start it."""
    m.sd.card = Card(**kw)
    r = m.call("dev_sd_init", ms=3000)
    b = m.sym(BUF) + 0x70000
    m.call("dev_sd_info", b)
    return r, dict(zip(("blocks", "clock", "retries", "slowdowns"),
                       (m.u32(b + 4 * k) for k in range(4))))


def _sd_check(m, rnd, places):
    b, c = m.sym(BUF), m.sd.card
    for block, n, off in places:
        d = rnd.randbytes(512 * n)
        guard = rnd.randbytes(8)
        m.uc.mem_write(b + off, d)
        assert m.call("dev_sd_write", block, b + off, n, ms=5000) == 0
        assert b"".join(c.get(block + k) for k in range(n)) == d
        m.uc.mem_write(b + off, bytes(512 * n) + guard)
        assert m.call("dev_sd_read", block, b + off, n, ms=5000) == 0
        assert m.mem(b + off, 512 * n + 8) == d + guard


def test_sd(m):
    rnd = random.Random(4)
    r, i = _sd(m)
    assert r == 0 and i["blocks"] == 1 << 15 and i["clock"] == 37_500_000, i
    _sd_check(m, rnd, ((0, 1, 0), (100, 64, 0), (7, 1, 3), (200, 21, 6), (32767, 1, 0)))
    b = m.sym(BUF)
    assert m.call("dev_sd_read", 32767, b, 2) != 0
    assert m.call("dev_sd_read", 0xFFFFFFFF, b, 2) != 0
    assert m.call("dev_sd_sync") == 0
    assert not m.sd.errors and not m.sd.card.errors, m.sd.errors + m.sd.card.errors


def test_sd_cards(m):
    """Old, without high speed, and of standard capacity."""
    rnd = random.Random(5)
    for kw, clock in (
        (dict(high_speed=False), 25_000_000),
        (dict(high_capacity=False, blocks=1 << 14), 37_500_000),
        (dict(high_capacity=False, version2=False, high_speed=False), 25_000_000),
    ):
        r, i = _sd(m, **kw)
        assert r == 0 and i["clock"] == clock, (kw, i)
        assert i["blocks"] == m.sd.card.blocks, i
        _sd_check(m, rnd, ((3, 1, 0), (1000, 16, 0)))
        assert not m.sd.errors and not m.sd.card.errors, (
            m.sd.errors + m.sd.card.errors
        )


def test_sd_errors(m):
    rnd = random.Random(6)
    # Board does not manage 37.5 MHz: goes down one step, nothing is lost.
    r, i = _sd(m)
    m.sd.flip = lambda hz: hz > 30_000_000
    _sd_check(m, rnd, ((50, 16, 0), (90, 1, 0)))
    b = m.sym(BUF) + 0x70000
    m.call("dev_sd_info", b)
    assert m.u32(b + 4) == 25_000_000 and m.u32(b + 12) == 1
    # An error now and then does not reduce the clock.
    r, i = _sd(m)
    count = iter(range(10**9))
    m.sd.flip = lambda hz: next(count) % 50 == 49
    _sd_check(m, rnd, [(k * 40, 16, 0) for k in range(8)])
    m.call("dev_sd_info", b)
    assert m.u32(b + 4) == 37_500_000 and m.u32(b + 8) >= 5
    m.sd.flip = None
    # No card, or removed. Must return and not hang.
    m.sd.card.present = False
    assert m.call("dev_sd_read", 0, m.sym(BUF), 4, ms=4000) != 0
    assert m.call("dev_sd_ready") == 0
    assert m.call("dev_sd_init", ms=3000) != 0
    assert not m.sd.errors, m.sd.errors[:4]


def test_storage(m):
    """Card formatted and checked by the tools of the computer."""
    import subprocess
    import tempfile

    rnd = random.Random(7)
    b = m.sym(BUF)

    def path(name):
        m.uc.mem_write(b, name.encode() + b"\0")
        return b

    with tempfile.TemporaryDirectory() as d:
        img = os.path.join(d, "card.img")

        def run(*a):
            subprocess.run(a, check=True, capture_output=True)

        for size, fat, cluster in ((64, "32", "1"), (16, "16", "4")):
            with open(img, "wb") as f:
                f.truncate(size << 20)
            run("/usr/sbin/mkfs.fat", "-F", fat, "-s", cluster, img)

            # File from another implementation, in pieces.
            data = rnd.randbytes(100_001)
            disk = Fat(open(img, "rb").read())
            disk.add("SYSTEM  VSB", data)
            m.sd.card = c = Card(blocks=size << 11)
            c.data = {
                k: bytes(disk.d[512 * k : 512 * k + 512]) for k in range(size << 11)
            }
            assert m.call("svc_storage_mount", ms=3000) == 0
            assert m.call("svc_storage_ready") == 1
            p = path("SYSTEM.VSB")
            assert m.call("svc_storage_size", p) == len(data)
            assert m.call("svc_storage_load", p, b + 0x1000, 0x40000, b + 256, ms=5000) == 0
            assert m.u32(b + 256) == len(data)
            assert m.mem(b + 0x1000, len(data)) == data
            assert m.call("svc_storage_load", p, b + 0x1000, 100, b + 256) != 0
            assert m.call("svc_storage_size", path("nothing.bin")) == 0xFFFFFFFF

            for n in (1, 70_000, 513):  # The last ones replace the first.
                new = rnd.randbytes(n)
                m.uc.mem_write(b + 0x1001, new)
                p = path("saved from device.dat")
                assert m.call("svc_storage_save", p, b + 0x1001, n, ms=9000) == 0
                raw = b"".join(c.get(k) for k in range(size << 11))
                assert Fat(raw).read("saved from device.dat") == new
            names = [e[0] for e in Fat(raw).entries()]
            assert names == ["SYSTEM.VSB", "saved from device.dat"], names
            assert Fat(raw).read("SYSTEM.VSB") == data
            open(img, "wb").write(raw)
            run("/usr/sbin/fsck.fat", "-n", img)
            assert m.call("svc_storage_load", p, b + 0x20000, 0x1000, b + 256) == 0
            assert m.mem(b + 0x20000, 513) == new
    assert not m.sd.errors and not c.errors, m.sd.errors + c.errors


def _disk(d, size, fat, cluster):
    """Empty card, formatted by the computer."""
    import subprocess

    img = os.path.join(d, "card.img")
    with open(img, "wb") as f:
        f.truncate(size << 20)
    subprocess.run(["/usr/sbin/mkfs.fat", "-F", fat, "-s", cluster, img],
                   check=True, capture_output=True)
    return Fat(open(img, "rb").read())


def _insert(m, disk, **kw):
    n = len(disk.d) // 512
    m.sd.card = c = Card(blocks=n, **kw)
    c.data = {k: bytes(disk.d[512 * k : 512 * k + 512]) for k in range(n)}
    assert m.call("svc_storage_mount", ms=3000) == 0
    return c


def _image(d, c):
    """What is in the card, once the computer finds nothing wrong in it."""
    import subprocess

    img = os.path.join(d, "card.img")
    raw = b"".join(c.get(k) for k in range(c.blocks))
    open(img, "wb").write(raw)
    r = subprocess.run(["/usr/sbin/fsck.fat", "-n", img], capture_output=True)
    assert r.returncode == 0, r.stdout.decode()[-300:]
    return Fat(raw)


class _Stream:
    """One of the streams of the test program, with its own buffer."""

    SIZE = 0x10000

    def __init__(self, m, k):
        self.m = m
        self.s = m.sym("g_test_streams") + k * m.stream_size
        self.buffer = m.sym(BUF) + 0x20000 + k * self.SIZE
        self.temp = m.sym(BUF) + 0x8000 * k + 0x1000
        self.name = m.sym(BUF) + 0x100 * k

    def path(self, name):
        self.m.uc.mem_write(self.name, name.encode() + b"\0")
        return self.name

    def open(self, name, offset=0):
        return self.m.call("svc_stream_open", self.s, self.path(name), offset,
                           self.buffer, self.SIZE)

    def create(self, name, reserve):
        return self.m.call("svc_stream_create", self.s, self.path(name), reserve,
                           self.buffer, self.SIZE, ms=9000)

    def read(self, n):
        n = self.m.call("svc_stream_read", self.s, self.temp, n)
        return self.m.mem(self.temp, n)

    def write(self, data):
        self.m.uc.mem_write(self.temp, data)
        return self.m.call("svc_stream_write", self.s, self.temp, len(data))

    def close(self, header=None):
        if header is None:
            return self.m.call("svc_stream_close", self.s, 0, 0, ms=9000)
        self.m.uc.mem_write(self.temp, header)
        return self.m.call("svc_stream_close", self.s, self.temp, len(header), ms=9000)

    def ended(self):
        return self.m.call("svc_stream_end", self.s) & 0xFF

    def failed(self):
        return self.m.call("svc_stream_failed", self.s) & 0xFF


def _streams(m):
    m.stream_size = m.u32(m.sym("g_test_stream_size"))
    return [_Stream(m, k) for k in range(4)]


def _read_all(m, rnd, s, limit=20000):
    got = bytearray()
    for _ in range(limit):
        if s.ended() or s.failed():
            break
        got += s.read(rnd.randrange(1, 0x7000))
        m.call("dev_sd_task")
        if rnd.random() < 0.3:
            m.call("delay_block_us", rnd.randrange(3000))
    return bytes(got)


def _write_all(m, rnd, s, data, limit=20000):
    done = 0
    for _ in range(limit):
        if done == len(data) or s.failed():
            break
        done += s.write(data[done : done + rnd.randrange(1, 0x7000)])
        m.call("dev_sd_task")
        if rnd.random() < 0.3:
            m.call("delay_block_us", rnd.randrange(3000))
    return done


def _sd_clean(m):
    errors = m.sd.errors + m.sd.card.errors
    assert not errors, errors[:4]


def test_stream(m):
    import tempfile

    rnd = random.Random(8)
    s = _streams(m)
    cache = Cache(m, [(m.sym(BUF) + 0x20000, 0x40000)])
    with tempfile.TemporaryDirectory() as d:
        for size, fat, cluster, n in ((64, "32", "1", 120_001), (16, "16", "4", 300_000)):
            disk = _disk(d, size, fat, cluster)
            data = rnd.randbytes(n)
            disk.add("PIECES  BIN", data)
            c = _insert(m, disk)
            for offset in (0, 1, 70_003, n):
                assert s[0].open("PIECES.BIN", offset) == 0
                assert _read_all(m, rnd, s[0]) == data[offset:]
                assert s[0].close() == 0
            assert s[0].open("PIECES.BIN", n + 1) != 0
            assert s[0].open("NOTHING.BIN") != 0
            # Closed in the middle, there can be a transfer in progress.
            assert s[0].open("PIECES.BIN") == 0
            assert s[0].close() == 0
            # Two written and one read at the same time, all of them complete.
            new = [rnd.randbytes(k) for k in (200_003, 90_112)]
            assert s[1].create("first file.wav", 400_000) == 0
            assert s[2].create("SECOND.WAV", 90_112) == 0
            assert s[0].open("PIECES.BIN") == 0
            done, got = [0, 0], bytearray()
            limit = m.now + 5000 * 300_000
            while done != [len(k) for k in new] or not s[0].ended():
                assert m.now < limit, (done, len(got))
                m.call("dev_sd_task")
                for k in (0, 1):
                    part = new[k][done[k] : done[k] + rnd.randrange(1, 0x7000)]
                    if part:
                        done[k] += s[1 + k].write(part)
                got += s[0].read(rnd.randrange(1, 0x7000))
                assert not any(x.failed() for x in s[:3])
            assert got == data
            assert s[0].close() == 0
            assert s[1].close(b"HEADER") == 0
            assert s[2].ended() and s[2].close() == 0
            disk = _image(d, c)
            assert disk.read("first file.wav") == b"HEADER" + new[0][6:]
            assert disk.read("SECOND.WAV") == new[1]
            assert disk.read("PIECES.BIN") == data
            _sd_clean(m)

        # Without free clusters together, and then without enough of them.
        disk = _disk(d, 16, "16", "4")
        disk.add("BIG     BIN", bytes(2048 * 4000))
        c = _insert(m, disk)
        assert s[0].create("scattered", 300_000) == 0
        assert _write_all(m, rnd, s[0], data) == len(data)
        assert s[0].close() == 0
        assert _image(d, c).read("scattered") == data
        assert s[0].create("too big", 30_000_000) != 0
        names = [e[0] for e in _image(d, c).entries()]
        assert names == ["BIG.BIN", "scattered"], names
    _sd_clean(m)
    assert cache.ops > 1000 and not cache.errors, cache.errors[:4]


def _stream_case(m, bad=None, bsydne=True, **kw):
    """Write a file, read it, and look at it from the computer."""
    import tempfile

    rnd = random.Random(9)
    s = _streams(m)[0]
    data = rnd.randbytes(300_000)
    cache = Cache(m, [(m.sym(BUF) + 0x20000, 0x40000)])
    with tempfile.TemporaryDirectory() as d:
        c = _insert(m, _disk(d, 16, "16", "4"), **kw)
        count = iter(range(10**9))
        m.sd.bsydne = bsydne
        m.sd.flip = bad and (lambda hz: bad(next(count)))
        assert s.create("a.bin", 500_000) == 0
        assert _write_all(m, rnd, s, data) == len(data)
        assert s.close() == 0
        assert s.open("a.bin") == 0
        assert _read_all(m, rnd, s) == data
        assert s.close() == 0
        assert _image(d, c).read("a.bin") == data
    assert not m.sd.errors and not cache.errors, (m.sd.errors[:4], cache.errors[:4])


def test_stream_errors(m):
    _stream_case(m, bad=lambda k: k % 90 == 89)


def test_stream_busy(m):
    """Controller does not tell when the card stops being busy."""
    _stream_case(m, bsydne=False)


def test_stream_stop(m):
    """Card does not confirm a write until it is told to stop."""
    _stream_case(m, needs_stop=True)


def test_stream_stop2(m):
    _stream_case(m, needs_stop=True, bad=lambda k: k % 90 == 89)


def test_stream_removed(m):
    """Card removed while in use. Everything ends, with an error."""
    import tempfile

    rnd = random.Random(10)
    s = _streams(m)[0]
    data = rnd.randbytes(200_000)
    with tempfile.TemporaryDirectory() as d:
        disk = _disk(d, 16, "16", "4")
        for write in (False, True):
            c = _insert(m, disk)
            assert s.create("a.bin", 500_000) == 0
            assert _write_all(m, rnd, s, data[:100_000]) == 100_000
            if not write:
                assert s.close() == 0
                assert s.open("a.bin") == 0
            c.present = False
            if write:
                assert _write_all(m, rnd, s, data) < len(data)
            else:
                assert len(_read_all(m, rnd, s)) < 100_000
            assert s.failed() and s.close() != 0
            assert m.call("svc_storage_ready") & 0xFF == 0
            # Another card works again.
            _insert(m, disk)
            assert s.create("a.bin", 100) == 0 and s.close() == 0


def _wav(bits, channels, frames, value, extra=b""):
    """Header and samples, `value` gives those of a frame."""
    import struct

    size = bits // 8
    body = b"".join(
        (v >> (32 - bits) & (1 << bits) - 1).to_bytes(size, "little")
        for k in range(frames)
        for v in value(k)[:channels]
    )
    fmt = struct.pack("<HHIIHH", 1, channels, 48000, 48000 * size * channels,
                      size * channels, bits)
    return (b"RIFF" + struct.pack("<I", 36 + len(extra) + len(body)) + b"WAVEfmt "
            + struct.pack("<I", 16) + fmt + extra + b"data"
            + struct.pack("<I", len(body)) + body)


def _tone(k):
    """Different in each frame, uses all of the bits."""
    s = lambda v: (v & 0xFFFFFFFF) - (v << 1 & 1 << 32)
    return s(k * 0x9E3779B1), s(k * 0x61C88647 + 0x12345678)


class _Audio:
    """The player and recorder, and files made without them."""

    def __init__(self, m, d, files=(), size=32):
        self.m, self.s, self.d = m, _streams(m)[0], d
        m.link.signal = _tone
        self.cache = Cache(m, [(m.sym(x), 256 << 10)
                               for x in ("g_play_buffer", "g_record_buffer")])
        disk = _disk(d, size, "16", "8")
        self.disk = disk
        for name, data in files:
            disk.add(name, data)
        self.card = _insert(m, disk)

    def play(self, name):
        self.m.link.played, self.m.link.gaps = [], 0
        return self.m.call("svc_audio_file_play", self.s.path(name), ms=3000)

    def record(self, name, bits, seconds):
        return self.m.call("svc_audio_file_record", self.s.path(name), bits,
                           seconds, ms=9000)

    def state(self, what="play"):
        return self.m.call(f"svc_audio_file_{what}_state")

    def run(self, ms):
        self.m.call("test_run", ms, ms=ms + 5000)

    def finish(self, step=3):
        for _ in range(400):
            if self.state() in (0, 4):
                break
            self.run(step)
        assert self.state() == 0, self.state()

    def check(self):
        errors = self.cache.errors + self.m.host.errors + self.m.sd.errors
        assert not errors, errors[:4]


def test_audio_formats(m):
    """Every format, and lengths which are not a whole block of the DSP."""
    import tempfile

    cases = ((16, 2, 3003), (24, 2, 2001), (32, 1, 1600), (24, 1, 5), (16, 1, 20))
    extra = b"LIST\x03\0\0\0abc\0"
    good = [(f"F{i}      WAV", _wav(*x, _tone, extra)) for i, x in enumerate(cases)]
    # Not for us: other rate, or not a file of this type.
    rate = [(48000).to_bytes(4, "little"), (44100).to_bytes(4, "little")]
    bad = [(f"B{i}      WAV", b) for i, b in enumerate(
        (_wav(16, 2, 100, _tone).replace(*rate, 1), bytes(200), b"RIFF"))]
    with tempfile.TemporaryDirectory() as d:
        a = _Audio(m, d)
        for name, data in good + bad:
            short = name[:2] + ".wav"
            assert a.s.create(short, len(data)) == 0
            assert a.s.write(data) == len(data) and a.s.close() == 0
        for i, (bits, channels, frames) in enumerate(cases):
            assert a.play(f"F{i}.wav") == 0
            a.finish()
            mask = -1 << (32 - bits)
            want = [tuple(v & mask for v in _tone(j)) for j in range(frames)]
            if channels == 1:
                want = [(x, x) for x, _ in want]
            got = m.link.played
            assert got[:frames] == want, (bits, channels)
            assert not any(x or y for x, y in got[frames:])
            assert len(got) == -(-frames // 16) * 16 and not m.link.gaps
        for i in range(len(bad)):
            assert a.play(f"B{i}.wav") != 0
        assert a.play("none.wav") != 0
        a.check()


def test_audio_file(m):
    """Play and record together, with a card that stops for 300 ms."""
    import tempfile

    n = 48_000
    with tempfile.TemporaryDirectory() as d:
        a = _Audio(m, d, [("LONG    WAV", _wav(16, 2, n, _tone))])
        assert a.record("rec.wav", 24, 20) == 0
        assert a.play("long.wav") == 0
        a.run(100)
        assert a.state() == 2 and a.state("record") == 2
        a.card.access_us = a.card.busy_us = lambda k: 300_000 if k % 6 == 5 else 150
        # Other files can be read meanwhile.
        assert m.call("svc_storage_size", a.s.path("long.wav"), ms=9000) == 44 + 4 * n
        a.finish(20)
        assert m.link.played == [tuple(v & -1 << 16 for v in _tone(j)) for j in range(n)]
        assert not m.link.gaps, m.link.gaps
        a.card.busy_us = lambda k: 150
        assert m.call("svc_audio_file_record_stop", ms=9000) == 0
        assert m.call("svc_audio_file_record_lost") == 0
        frames = m.call("svc_audio_file_record_position")
        assert frames > 47_000, frames
        rec = _image(d, a.card).read("rec.wav")
        first = next(j for j in range(m.link.sent) if _tone(j)[0] & -256 ==
                     int.from_bytes(b"\0" + rec[44:47], "little", signed=True))
        assert rec == _wav(24, 2, frames, lambda j: _tone(first + j))
        a.check()


def test_audio_limits(m):
    """Recording that fills its space, and card removed while playing."""
    import tempfile

    with tempfile.TemporaryDirectory() as d:
        a = _Audio(m, d, [("LONG    WAV", _wav(24, 2, 96_000, _tone))])
        assert a.record("rec.wav", 16, 1) == 0
        a.run(1200)
        assert a.state("record") == 0
        assert len(_image(d, a.card).read("rec.wav")) == 44 + 48_000 * 4
        assert a.play("long.wav") == 0
        a.run(50)
        a.card.present = False
        a.run(1500)
        assert a.state() == 4
        a.check()


def test_audio_load(m):
    """Work of the CPU to play and record at the same time."""
    import tempfile

    with tempfile.TemporaryDirectory() as d:
        a = _Audio(m, d, [("LONG    WAV", _wav(24, 2, 96_000, _tone))])
        m.count()

        def measure(ms):
            i, t, q = m.instructions, m.now, dict(m.irq_count)
            a.run(ms)
            t = (m.now - t) / CPU_HZ
            irq = sum(m.irq_count.get(k, 0) - q.get(k, 0) for k in (11, 12, 16))
            return (m.instructions - i) / t / 1e6, irq / t

        idle, _ = measure(100)
        assert a.record("rec.wav", 24, 20) == 0
        assert a.play("long.wav") == 0
        a.run(150)
        reads = a.card.reads
        load, irq = measure(500)
        assert not m.link.gaps
        print(f"           play and record: {load - idle:.2f} million instructions "
              f"per second, {irq:.0f} interrupts of the card", flush=True)
        assert a.card.reads > reads
        assert load - idle < 9 and irq < 350  # File is in pieces of 4 KB.
        a.check()


def test_rtos_services(m):
    """Other tasks run at the same time, nothing changes for the kernel."""
    m.call("rtos_load")
    load = m.u32(m.sym("g_load"))
    for f in (test_flash_dsp, test_sd, test_storage, test_audio_file,
              test_audio_limits, test_sd_errors, test_stream_removed):
        copy = os.fork()
        if not copy:
            code = 1
            try:
                f(m)
                assert m.u32(m.sym("g_load")) > load + 100
                stack = m.mem(m.sym("g_service_stack"), 1600)
                assert stack == struct.pack("<I", 0xDEADC0DE) * 400 or not any(stack)
                code = 0
            except BaseException:
                traceback.print_exc()
            os._exit(code)
        assert os.waitstatus_to_exitcode(os.waitpid(copy, 0)[1]) == 0, f


def test_rtos_files(m):
    """Several tasks with files, while two of them are played and recorded."""
    import tempfile

    n = 60_000
    with tempfile.TemporaryDirectory() as d:
        a = _Audio(m, d, [("LONG    WAV", _wav(24, 2, n, _tone))])
        a.card.access_us = lambda k: 40_000 if k % 40 == 39 else 150
        m.link.played, m.link.gaps = [], 0
        start = len(m.dsp.messages)
        names = m.sym(BUF) + 0x70000
        m.uc.mem_write(names, b"long.wav\0\0\0\0rec.wav\0")
        r = m.call("rtos_files", names, names + 12, 600, ms=20_000)
        assert r == 0, f"line {r}"
        turns, free = m.u32(m.sym("g_file_turns")), m.u32(m.sym("g_service_stack_free"))
        print(f"           {turns} files saved and read, {free} words of stack "
              "never used by the services", flush=True)
        assert turns > 20 and free > 300
        assert not m.link.gaps, m.link.gaps
        assert m.call("svc_audio_file_record_lost") == 0
        frames = m.call("svc_audio_file_record_position")
        assert frames > 27_000, frames

        # It was played twice, and stopped.
        tone = [tuple(v & -1 << 8 for v in _tone(j)) for j in range(n)]
        again = m.link.played.index(tone[0], 1)
        assert again > 13_000 and len(m.link.played) - again > 13_000
        assert m.link.played[:again] == tone[:again]
        assert m.link.played[again:] == tone[: len(m.link.played) - again]

        image = _image(d, a.card)  # Also checks the file system.
        rec = image.read("rec.wav")
        first = next(j for j in range(m.link.sent) if _tone(j)[0] & -256 ==
                     int.from_bytes(b"\0" + rec[44:47], "little", signed=True))
        assert rec == _wav(24, 2, frames, lambda j: _tone(first + j))

        m.call("test_run", 20)
        sent = {0: [], 1: []}
        for kind, what, data in m.dsp.messages[start:]:
            if len(data) == 8:
                module, index, value = struct.unpack("<HHI", data)
                assert value == (index * 0x01010101 + module) & 0xFFFFFFFF
                sent[module].append(index)
        assert sum(map(len, sent.values())) == turns, sent
        assert all(x == list(range(len(x))) for x in sent.values())
        a.check()


def test_rtos_app(m):
    """Tasks created by the application when it starts."""
    if m.symbols.get("g_reference_main"):
        return
    n = boot(m.elf, m.ldr)
    n.flash = Flash(n)
    n.w32(n.sym("g_make_tasks"), 0x80000001)
    runs, made = n.sym("g_app_runs"), n.sym("g_made_runs")
    assert n.run(4000, lambda: n.u32(runs) > 3)
    a, b = n.u32(runs), n.u32(made)
    n.run(200)
    # Main loop is a task and continues.
    assert n.u32(runs) - a > 100 and 19 <= n.u32(made) - b <= 21


def main():
    """Start once, then run each test in a copy of the machine."""
    d, build, names = sys.argv[1], sys.argv[2], sys.argv[3:]
    tests = [
        (k[5:], f)
        for k, f in globals().items()
        if k.startswith("test_") and callable(f) and (not names or k[5:] in names)
    ]
    m = started(os.path.join(d, build + ".elf"), os.path.join(d, "dsp.ldr"))
    print(f"  {build:8} started, {m.ms():.0f} ms", flush=True)
    jobs = {}
    for name, f in tests:
        pid = os.fork()
        if not pid:
            code = 1
            try:
                f(m)
                print(f"  {build:8} {name:14} ok", flush=True)
                code = 0
            except BaseException as e:
                where = traceback.extract_tb(e.__traceback__)
                here = [
                    x for x in where if os.path.basename(x.filename)[:5] == "test_"
                ][-1]
                print(
                    f"  {build:8} {name:14} FAILED {e!r}\n"
                    f"    line {here.lineno}: {here.line}",
                    flush=True,
                )
            os._exit(code)
        jobs[pid] = name
    bad = sum(os.waitstatus_to_exitcode(os.waitpid(p, 0)[1]) != 0 for p in jobs)
    print(f"  {build:8} {len(jobs) - bad} of {len(jobs)} passed")
    sys.exit(bool(bad))


if __name__ == "__main__":
    main()
