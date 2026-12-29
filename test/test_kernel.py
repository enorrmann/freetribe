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
from emu.periph import Panel
from emu.sd import Card
from emu.usb import Computer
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


def test_panel_lost(m):
    """First greeting is not heard, and the second answer loses a byte."""
    Panel.answers = (0, 4)
    m = started(m.elf, m.ldr)
    greetings = [x for x in m.panel.messages if x[0] == 0x80]
    assert len(greetings) == 3, greetings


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
    assert m.call("flash_id") == 0xC22017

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
            for flag in (1, 2):
                assert m.call("svc_audio_link_claim", flag) == 0
                assert m.call("svc_audio_link_claim", flag) != 0
                assert m.call("svc_audio_link_start", flag) == 0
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
    # Each direction stops without changing the other.
    m.call("svc_audio_link_release", 1)
    n = k.sent
    m.call("delay_block_us", 2000)
    assert k.sent > n and m.call("svc_audio_link_claim", 2) != 0
    m.call("svc_audio_link_release", 2)
    m.call("delay_block_us", 1000)
    n = k.sent
    m.call("delay_block_us", 2000)
    assert k.sent == n and not m.host.errors


def test_ipc(m):
    """Any memory of the DSP, while audio goes through the same port."""
    rnd = random.Random(8)
    b, h, k = m.sym(BUF), m.host, m.link
    assert m.call("svc_ipc_open") == 0
    for n in (32, 1024, 1056, 0x18000):
        d = rnd.randbytes(n)
        m.uc.mem_write(b + 2, d)
        assert m.call("svc_ipc_write", 0x00200000, b + 2, n) == 0
        assert h.peek(0x00200000, n) == d
        m.uc.mem_write(b + 0x40000, bytes(n + 4))
        assert m.call("svc_ipc_read", 0x00200000, b + 0x40000, n) == 0
        assert m.mem(b + 0x40000, n + 4) == d + bytes(4)
    for a, n in ((b + 1, 32), (b, 48)):
        assert m.call("svc_ipc_read", 0x00200000, a, n) != 0
    assert m.call("svc_ipc_read", 0x00200000, b, 0) == 0

    # In order, and the last one submits itself again.
    _opened(m)
    k.signal = lambda j: (j, -j)
    assert m.call("svc_audio_link_claim", 2) == 0
    assert m.call("svc_audio_link_start", 2) == 0
    d = rnd.randbytes(0x20000)
    m.uc.mem_write(b, d + bytes(0x20000))
    assert m.call("test_ipc_queue", 0x00300000, b, 0xF000) == 0
    got, worst = [], 0
    for _ in range(100):
        t = m.now
        m.call("svc_background_task")
        worst = max(worst, m.now - t)
        m.call("delay_block_us", 500)
        assert m.call("svc_audio_link_update") == 0
        n = m.call("svc_audio_link_capture", b + 0x50000, 512)
        got += struct.iter_unpack("<ii", m.mem(b + 0x50000, 8 * n))
        if m.u32(m.sym("g_ipc_done")) == 5:
            break
    assert m.u32(m.sym("g_ipc_order")) == 0x02466, hex(m.u32(m.sym("g_ipc_order")))
    assert m.mem(b, 0x20000) == d
    assert m.mem(b + 0x20000, 0xF000) == d[:0xF000]
    assert m.mem(b + 0x30000, 0x48) == d[0x10000:0x10040] + bytes(8)
    assert len(got) > 100 and got == [(v, -v) for v in range(got[0][0], got[0][0] + len(got))]
    assert worst < 0.7 * CPU_HZ / 1000, worst
    assert not h.errors and m.call("svc_ipc_errors") == 0, h.errors[:3]

    # DSP in reset. Nothing is left waiting.
    h.enable(False)
    assert m.call("svc_ipc_open") != 0
    assert m.call("test_ipc_queue", 0x00300000, b, 0x1000) == 0
    m.call("test_run", 20)
    assert m.u32(m.sym("g_ipc_done")) == 5
    assert m.u32(m.sym("g_ipc_order")) == 0x13577
    assert m.call("svc_ipc_errors") == 5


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


def _sd_error(m, i):
    b = m.sym(BUF) + 0x70100
    m.call("dev_sd_error", i, b)
    return dict(zip(("block", "count", "clock", "events", "card", "left",
                     "ms", "command", "lost", "inserted"),
                    struct.unpack("<5I2H3B", m.mem(b, 27))))


def test_sd_errors(m):
    rnd = random.Random(6)
    first = m.call("dev_sd_error_count")
    # Board does not manage 37.5 MHz: goes down one step, nothing is lost.
    r, i = _sd(m)
    m.sd.flip = lambda hz: hz > 30_000_000
    _sd_check(m, rnd, ((50, 16, 0), (90, 1, 0)))
    b = m.sym(BUF) + 0x70000
    m.call("dev_sd_info", b)
    assert m.u32(b + 4) == 25_000_000 and m.u32(b + 12) == 1
    # Three times the same, and it knows what they were.
    assert m.call("dev_sd_error_count") == first + 3 == first + m.u32(b + 8)
    for k in range(3):
        e = _sd_error(m, first + k)
        assert e["events"] & 0x20 and e["command"] == 25, e
        assert (e["block"], e["count"], e["clock"]) == (50, 16, 37_500_000), e
        assert e["card"] >> 9 & 15 == 4 and e["inserted"] and not e["lost"], e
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
    first = m.call("dev_sd_error_count")
    # Slices that end anywhere, or the emulator never finds interrupts enabled.
    quantum, m.quantum = m.quantum, 37
    assert m.call("dev_sd_read", 0, m.sym(BUF), 4, ms=4000) != 0
    m.quantum = quantum
    assert m.call("dev_sd_ready") == 0
    assert m.call("dev_sd_init", ms=3000) != 0
    assert m.call("dev_sd_error_count") == first + 2
    e = _sd_error(m, first)
    assert e["lost"] and e["card"] == 0 and e["ms"] >= 740 and e["events"] & 0x10, e
    assert (e["command"], e["block"], e["count"]) == (18, 0, 4), e
    e = _sd_error(m, first + 1)
    assert e["lost"] and e["count"] == 0 and e["events"] & 0x10, e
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


def _put(m, disk, **kw):
    """Card in its place, nobody has looked at it yet."""
    n = len(disk.d) // 512
    m.sd.card = c = Card(blocks=n, **kw)
    c.data = {k: bytes(disk.d[512 * k : 512 * k + 512]) for k in range(n)}
    return c


def _insert(m, disk, **kw):
    c = _put(m, disk, **kw)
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


class _Usb:
    """The sound card, connected to a computer."""

    def __init__(self, m, latency=256, ppm=0, **kw):
        self.m, self.pc = m, Computer(m, ppm, **kw)
        # 24 bits. Never silence, to know where it starts.
        m.link.signal = lambda k: (self.word(k + 1), self.word(~k))
        self.pc.source = lambda k: (k + 1, ~k)
        assert m.call("svc_usb_audio_start", latency) == 0
        self.found = self.pc.do(self.pc.find())

    @staticmethod
    def word(v):
        v = v << 8 & 0xFFFFFFFF
        return v - (1 << 32) if v >> 31 else v

    def use(self, **kw):
        self.pc.do(self.pc.use(**kw))

    def run(self, ms):
        self.m.call("test_run", ms, ms=ms + 5000)

    def status(self):
        a = self.m.sym(BUF) + 0x7F000
        self.m.call("svc_usb_audio_status", a)
        names = ("play_level", "record_level", "play_gaps", "record_gaps", "errors")
        out = dict(zip(("connected", "playing", "recording"), self.m.mem(a, 3)))
        out.update(zip(names, struct.unpack("<5I", self.m.mem(a + 4, 20))))
        return out

    def played(self):
        """Position of each frame that the DSP has played."""
        out = [(a >> 8) - 1 for a, _ in self.m.link.played]
        assert self.m.link.played == [(self.word(k + 1), self.word(~k)) for k in out]
        return out

    def recorded(self):
        frames = self.pc.recorded()
        out = [a - 1 for a, _ in frames if a]
        assert [x for x in frames if x[0]] == [(k + 1, ~k) for k in out]
        assert all(x == (0, 0) for x in frames if not x[0])
        return out

    def check(self):
        errors = self.m.usb.errors + self.pc.errors + self.m.host.errors
        assert not errors, errors[:4]


def _steps(v):
    """Places where a list is not consecutive."""
    return [(a, b) for a, b in zip(v, v[1:]) if b != a + 1]


def test_usb_device(m):
    """What a computer asks to know what it is, and what we do not support."""
    u = _Usb(m)
    pc, (device, config) = u.pc, u.found
    assert m.syscfg.reg[0x184] & 0xFFFF == 0x4972  # As factory firmware.
    assert device[:8] == bytes([18, 1, 0, 2, 0, 0, 0, 64])
    assert m.usb.memory() == 64 + 1024 + 8 + 1024
    assert u.status()["connected"]

    # Whole list of descriptors, with the rules of Audio Class 1.
    k, items = 0, []
    while k < len(config):
        assert config[k] >= 2
        items.append(config[k : k + config[k]])
        k += config[k]
    assert k == len(config) and config[4] == 3
    control = next(i for i, x in enumerate(items) if x[1:3] == b"\x24\x01")
    end = next(i for i, x in enumerate(items) if i > control and x[1] == 4)
    total = items[control][5] | items[control][6] << 8
    assert sum(map(len, items[control:end])) == total
    units = {x[3]: x for x in items[control + 1 : end]}
    assert len(units) == 4 and units[2][7] == 1 and units[4][7] == 3
    points = [x for x in items if x[1] == 5]
    assert [(x[2], x[3], x[4] | x[5] << 8, x[6], x[7], x[8]) for x in points] == [
        (0x01, 5, 294, 1, 0, 0x81), (0x81, 0x11, 3, 1, 3, 0), (0x82, 5, 294, 1, 0, 0)]
    alternates = [(x[2], x[3], x[4]) for x in items if x[1] == 4]
    assert alternates == [(0, 0, 0), (1, 0, 0), (1, 1, 2), (2, 0, 0), (2, 1, 1)]

    assert pc.do(pc.text(1)) == "Freetribe" and pc.do(pc.text(2)) == "Freetribe Audio"
    assert pc.do(pc.descriptor(3, 0)) == b"\x04\x03\x09\x04"
    for n in (1, 8, 9, 63, 64, 65, 128, 182, 183, 184, 255, 4096):
        assert pc.do(pc.descriptor(2, length=n)) == config[:n], n

    stall = ((0x80, 6, 6 << 8, 0, 10), (0x80, 6, 3 << 8 | 3, 0x409, 255),
             (0x80, 6, 0xF << 8, 0, 5), (0, 9, 2, 0, 0), (1, 11, 2, 1, 0),
             (1, 11, 1, 0, 0), (1, 11, 0, 3, 0), (0x21, 1, 0x100, 0x81, 0),
             (0xA1, 0x81, 0x100, 0x200, 2), (0xC0, 1, 0, 0, 4), (0x80, 6, 2 << 8 | 1, 0, 9))
    for i, x in enumerate(stall):
        assert pc.do(pc.control(*x)) == "STALL", x
        # Next one works, whatever was refused.
        assert pc.do(pc.control(0x80, 8, length=1)) == b"\x01"

    # Computer leaves in the middle.
    for stop in (1, 2):
        assert pc.do(pc.descriptor(2, length=183, stop=stop)) == config[:64 * stop]
        assert pc.do(pc.descriptor(1, length=18)) == device
    assert pc.do(pc.control(0x80, 0, length=2)) == b"\x01\x00"
    assert pc.do(pc.control(0x81, 0, 0, 1, 2)) == bytes(2)
    assert pc.do(pc.control(2, 1, 0, 0x81)) == b""
    pc.do(pc.control(1, 11, 1, 2))
    assert pc.do(pc.control(0x81, 10, 0, 2, 1)) == b"\x01"
    assert pc.do(pc.control(0x81, 10, 0, 1, 1)) == b"\x00"

    # A text which fills its last packet, so an empty one has to follow.
    text = bytes(range(65, 96))
    m.uc.mem_write(m.sym(BUF), text + b"\0")
    m.w32(m.sym("g_strings"), m.sym(BUF))
    assert pc.do(pc.text(1)) == text.decode()
    assert len(pc.do(pc.descriptor(3, 1, length=64))) == 64
    m.uc.mem_write(m.sym(BUF), b"short\0")
    assert pc.do(pc.text(1)) == "short"

    # Another computer, then it is turned off.
    pc.suspend()
    u.run(10)
    assert not u.status()["connected"]
    assert pc.do(pc.find(address=77)) == u.found
    assert pc.do(pc.control(0x81, 10, 0, 2, 1)) == b"\x00"
    assert pc.do(pc.control(0, 9, 0)) == b"" and not u.status()["connected"]
    assert pc.do(pc.control(0x81, 10, 0, 2, 1)) == "STALL"
    m.call("svc_usb_audio_stop")
    assert not m.usb.connected()
    assert m.call("svc_usb_audio_start", 5) != 0
    assert m.call("svc_usb_audio_start", 128) == 0
    assert pc.do(pc.find(address=3)) == u.found
    u.check()


def _usb_stream(m, latency, ppm, dsp_ppm, ms=1200, **kw):
    """Both directions without losing nor repeating a single frame."""
    m.link.period = m.link.period * (1 - dsp_ppm / 1e6)
    u = _Usb(m, latency, ppm, **kw)
    u.use(play=True, record=True)
    u.run(ms)
    s = u.status()
    assert s["playing"] and s["recording"], s
    assert not (s["play_gaps"] or s["record_gaps"] or s["errors"]), s
    a, b = u.played(), u.recorded()
    assert len(a) > 47 * (ms - 60) and len(b) > 47 * (ms - 60), (len(a), len(b))
    assert not _steps(a) and not _steps(b) and not m.link.gaps, (_steps(a)[:3], _steps(b)[:3])
    assert u.pc.missing <= 2, u.pc.missing
    # Time from one side to the other.
    late = u.pc.sent - a[-1], m.link.sent - b[-1]
    assert max(late) < latency + 180, late
    # Stopping leaves the DSP to others.
    u.use(play=False, record=False)
    u.run(20)
    for flag in (1, 2):
        assert m.call("svc_audio_link_claim", flag) == 0
    s = u.status()
    assert not (s["play_gaps"] or s["record_gaps"]) and not s["playing"], s
    u.check()
    return u, late


def test_usb_audio(m):
    u, late = _usb_stream(m, 256, 0, 0)
    print(f"           frames from side to side: {late[0]} and {late[1]}", flush=True)


def test_usb_fast(m):
    """Clock of the codec is faster than the one of the computer."""
    u, _ = _usb_stream(m, 256, -1000, 1500, 2500, seed=2)
    rate = sum(u.pc.rates[-50:]) / 50 / (1 << 14)
    assert abs(rate / 48 - 1.0025) < 0.0015, rate


def test_usb_slow(m):
    u, _ = _usb_stream(m, 384, 1000, -1500, 2500, seed=3)
    rate = sum(u.pc.rates[-50:]) / 50 / (1 << 14)
    assert abs(rate / 48 - 0.9975) < 0.0015, rate


def test_usb_short(m):
    """Lowest latency."""
    _usb_stream(m, 128, 200, -200, seed=4)


def test_usb_gaps(m):
    """Something is late or missing. It goes on, and old audio is not heard."""
    u = _Usb(m)
    pc = u.pc
    u.use(play=True, record=True)
    u.run(100)

    # Computer stops sending for a while.
    pc.pause = True
    u.run(60)
    s = u.status()
    assert s["play_gaps"] == 1 and not s["playing"], s
    pc.pause = False
    u.run(100)
    a = u.played()
    assert len(_steps(a)) <= 1 and pc.sent - a[-1] < 450, (_steps(a), pc.sent, a[-1])

    # Main loop is late, more than what is stored.
    for late in (3, 9, 30):
        m.call("delay_block_us", late * 1000, ms=100)
        u.run(80)
        s = u.status()
        assert s["playing"] and s["recording"], (late, s)
        a, b = u.played(), u.recorded()
        assert pc.sent - a[-1] < 450 and m.link.sent - b[-1] < 450, late
        if late == 3:
            assert s["play_gaps"] == 1 and s["record_gaps"] == 0, s
    assert 2 <= s["play_gaps"] <= 4 and 1 <= s["record_gaps"] <= 4, s
    # Always forward.
    assert all(y > x for x, y in _steps(a)) and all(y > x for x, y in _steps(b))

    # Used again at once, by another program.
    pc.packets.clear()
    u.use(play=False, record=False)
    u.run(5)
    m.link.played.clear()
    u.use(play=True, record=True)
    u.run(60)
    a, b = u.played(), u.recorded()
    assert len(a) > 1500 and not _steps(b), (len(a), _steps(b))
    assert len(_steps(a)) <= 1, _steps(a)

    # Asleep, or disconnected without notice.
    pc.suspend()
    u.run(30)
    s = u.status()
    assert not s["connected"] and not s["playing"]
    for flag in (1, 2):
        assert m.call("svc_audio_link_claim", flag) == 0
        m.call("svc_audio_link_release", flag)
    pc.resume()
    u.run(100)
    s = u.status()
    assert s["connected"] and s["playing"] and s["recording"], s
    pc.suspend()
    u.run(10)
    pc.do(pc.find())
    m.link.played.clear()
    pc.packets.clear()
    u.use(play=True, record=True)
    u.run(200)
    assert not _steps(u.played()) and not _steps(u.recorded())
    assert u.status()["playing"] and len(u.played()) > 8000
    errors = m.usb.errors + m.host.errors
    assert not errors, errors[:4]


def test_usb_ignored(m):
    """Computer that always sends 48 frames, as some do."""
    m.link.period *= 1 + 5000 / 1e6
    u = _Usb(m, feedback=False)
    u.use(play=True, record=True)
    u.run(2000)
    a, s = u.played(), u.status()
    steps = _steps(a)
    assert 1 <= len(steps) <= 3 and s["play_gaps"] == len(steps), (steps, s)
    assert all(100 < y - x < 400 for x, y in steps), steps
    assert pc_level(u) < 700 and not _steps(u.recorded())
    u.check()


def pc_level(u):
    return u.pc.sent - u.played()[-1]


def test_usb_file(m):
    """Files and the computer want the same direction of the DSP."""
    import tempfile

    n = 14_400
    with tempfile.TemporaryDirectory() as d:
        a = _Audio(m, d, [("LONG    WAV", _wav(24, 2, n, _tone))])
        u = _Usb(m)
        m.link.signal = _tone
        assert a.play("long.wav") == 0
        u.use(play=True, record=True)
        u.run(100)
        s = u.status()
        assert not s["playing"] and s["recording"] and a.state() == 2, s
        assert a.record("rec.wav", 24, 20) != 0 and a.state("record") == 0
        a.finish()
        tone = [tuple(v & -1 << 8 for v in _tone(j)) for j in range(n)]
        assert m.link.played[:n] == tone and not m.link.gaps
        m.link.played.clear()
        u.run(60)
        assert not _steps(u.played()) and len(u.played()) > 1500
        assert u.status()["playing"] and a.play("long.wav") != 0
        u.run(20)
        assert not _steps(u.played()) and len(u.played()) > 700
        assert not u.status()["play_gaps"]
        u.use(play=False)
        u.run(20)
        assert a.play("long.wav") == 0
        a.finish()
        assert m.link.played[-n:] == tone
        u.check()
        a.check()


def test_usb_load(m):
    """Work of the CPU for both directions."""
    m.count()

    def measure(ms):
        i, t = m.instructions, m.now
        m.call("test_run", ms, ms=ms + 5000)
        return (m.instructions - i) / ((m.now - t) / CPU_HZ) / 1e6

    idle = measure(100)
    u = _Usb(m)
    waiting = measure(100) - idle
    u.use(play=True, record=True)
    u.run(100)
    load = measure(400) - idle
    assert not u.status()["play_gaps"]
    print(f"           play and record: {load:.2f} million instructions per second, "
          f"{waiting:.2f} while connected", flush=True)
    assert load < 11 and waiting < 0.2
    u.check()


def test_rtos_services(m):
    """Other tasks run at the same time, nothing changes for the kernel."""
    m.call("rtos_load")
    load = m.u32(m.sym("g_load"))
    for f in (test_flash_dsp, test_sd, test_storage, test_audio_file,
              test_audio_limits, test_sd_errors, test_stream_removed,
              test_usb_short, test_usb_file):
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
        assert turns > 14 and free > 300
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
