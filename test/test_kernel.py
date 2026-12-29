"""Kernel drivers called one by one, on a machine that has started."""

import os
import random
import sys
import traceback

from emu.flash import Flash
from test_boot import boot

BUF = "g_test_buffer"


def started(elf, ldr):
    m = boot(elf, ldr)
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
                here = [x for x in where if x.filename == __file__][-1]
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
