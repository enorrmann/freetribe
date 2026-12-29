"""Whole firmware from reset to application."""

import sys

from emu.dsp import Dsp
from emu.machine import Machine
from emu.periph import standard


def boot(elf, ldr):
    m = standard(Machine(elf))
    m.dsp = Dsp(m, open(ldr, "rb").read())
    return m


if __name__ == "__main__":
    import time

    t = time.time()
    m = boot(sys.argv[1], sys.argv[2])
    ok = m.run(3000, lambda: m.dsp.running)
    print("boot", ok, len(m.dsp.boot), len(m.dsp.ldr), f"{m.ms():.1f} ms", hex(m.dsp.boot_format or 0), m.where())
    n = lambda: len(m.dsp.messages)
    m.run(200)
    print("messages", n(), m.dsp.messages[:3], "errors", m.dsp.errors[:3], m.spi1.errors[:3])
    print("irq", m.irq_count, "leds", len(m.panel.messages), m.where(), f"{m.ms():.0f} ms in {time.time() - t:.1f} s")
