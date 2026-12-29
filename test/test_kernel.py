"""Kernel drivers called one by one, on a machine that has started."""

import os
import random
import sys

from emu.flash import Flash
from test_boot import boot

BUF = "g_test_buffer"


def started(elf, ldr):
    m = boot(elf, ldr)
    m.flash = Flash(m)
    assert m.run(4000, lambda: m.u32(m.sym("g_app_runs")) > 3), m.where()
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


def main():
    d = sys.argv[1]
    names = sys.argv[3:]
    m = started(os.path.join(d, sys.argv[2] + ".elf"), os.path.join(d, "dsp.ldr"))
    bad = 0
    for k, f in list(globals().items()):
        if k.startswith("test_") and callable(f) and (not names or k[5:] in names):
            try:
                f(m)
                print(f"  {sys.argv[2]:8} {k[5:]:14} ok")
            except Exception as e:
                bad += 1
                import traceback

                print(f"  {sys.argv[2]:8} {k[5:]:14} FAILED {e!r}")
                traceback.print_exc()
    sys.exit(bool(bad))


if __name__ == "__main__":
    main()
