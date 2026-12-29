"""Diagnostic firmware from start to end. Speeds are not those of the device."""

import sys
import tempfile

from emu.flash import Flash
from test_boot import boot
from test_kernel import _disk, _image, _put


def messages(m):
    """Text of all SysEx messages."""
    parts = bytes(m.uart1.tx).split(b"\xf7")
    return "".join(x[1:].decode() for x in parts[:-1] if x[:1] == b"\xf0")


def main():
    m = boot(sys.argv[1] + "/diag.elf", sys.argv[1] + "/diag.ldr")
    m.flash = Flash(m)
    m.dsp.profile = 172032
    done = m.sym("g_diag_finished")
    with tempfile.TemporaryDirectory() as d:
        _put(m, _disk(d, 32, "16", "8"))
        shown = 0
        while not m.u32(done):
            # As it goes, to see where it stops.
            assert not m.run(100, lambda: m.u32(done)) or m.u32(done)
            new = messages(m)
            print(new[shown:], end="", flush=True)
            shown = len(new)
            assert m.ms() < 40_000, m.where()
        m.run(100)
        text = _image(d, m.sd.card).read("DIAG.TXT").decode()
    sent = messages(m)
    print(sent[shown:])
    lines = text.splitlines()
    assert text in sent, "text by MIDI is not the same"
    # Emulator executes one instruction in each cycle.
    bad = [x for x in lines if x[:1] == "!" and "Clock" not in x]
    assert not bad, bad
    assert max(map(len, lines)) <= 21, max(lines, key=len)
    errors = m.usb.errors + m.host.errors + m.sd.errors + m.spi1.errors + m.flash.errors
    assert not errors, errors[:4]
    print("ok")


main()
