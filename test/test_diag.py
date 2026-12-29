"""Diagnostic firmware from start to end. Speeds are not those of the device."""

import random
import sys
import tempfile

from emu.flash import Flash
from test_boot import boot
from test_kernel import _disk, _image, _insert, _put


def messages(m):
    """Text of all SysEx messages."""
    parts = bytes(m.uart1.tx).split(b"\xf7")
    return "".join(x[1:].decode() for x in parts[:-1] if x[:1] == b"\xf0")


def check(text):
    lines = text.splitlines()
    # Emulator executes one instruction in each cycle.
    bad = [x for x in lines if x[:1] == "!" and "Clock" not in x]
    assert not bad, bad
    assert max(map(len, lines)) <= 21, max(lines, key=len)
    assert lines[-1].startswith("Errors: "), lines[-1]


def test_copy(out):
    """Copy of the flash that is wrong, or that is there already."""
    m = boot(out + "/diag.elf", out + "/diag.ldr")
    m.flash = f = Flash(m)
    f.data[:0x40000] = random.Random(1).randbytes(0x40000)
    f.data[:4] = b"TIPA"
    assert m.run(3000, lambda: m.dsp.running)
    m.run(50)
    size = m.sym("g_flash_size")
    m.w32(m.sym("g_diag_copy_limit"), 0x40000)

    def run():
        n = len(messages(m))
        m.w32(size, 0x800000)
        m.call("_backup", ms=20_000)
        m.run(100)
        return messages(m)[n:]

    with tempfile.TemporaryDirectory() as d:
        assert "No card" in run()
        absent, m.gpio.inputs[4, 1] = m.gpio.inputs[4, 1], lambda: False
        assert "!Card does not answer" in run()
        m.gpio.inputs[4, 1] = absent
        disk = _disk(d, 32, "16", "8")
        fat, disk.d = disk.d, bytes(len(disk.d))
        _put(m, disk)
        assert m.call("svc_storage_mount", ms=3000) != 0
        assert "!Card has no FAT" in run()
        disk.d = fat
        _insert(m, disk)

        # Flash gives something else the second time.
        old, count = f.byte, [0]

        def byte(*a):
            count[0] += 1
            r = old(*a)
            return r ^ 1 if count[0] == 0x60000 and r is not None else r

        m.spi1.slaves[0] = byte
        assert "!Not saved" in run() and count[0] > 0x60000
        m.spi1.slaves[0] = old
        names = [e[0] for e in _image(d, m.sd.card).entries()]
        assert not {"FLASH.BIN", "FLASH.NEW"} & set(names), names

        assert "Saved FLASH.BIN" in run()
        copy = bytes(f.data[:0x40000])
        assert _image(d, m.sd.card).read("FLASH.BIN") == copy

        # Same as after an update.
        for i in (0x20000, 0x20001, 0x3FFFF):
            f.data[i] ^= 0xFF
        text = run()
        assert "Boot     0" in text and "Firmware 3" in text and "Data     0" in text and "!" not in text, text
        f.data[0x1FFFF] ^= 0xFF
        assert "!Boot     1" in run()
        assert _image(d, m.sd.card).read("FLASH.BIN") == copy, "copy was changed"

        # Of another size, it is not replaced.
        m.w32(m.sym("g_diag_copy_limit"), 0x60000)
        assert "!Bad FLASH.BIN" in run()
        assert _image(d, m.sd.card).read("FLASH.BIN") == copy
    assert not f.erased and not f.errors


def test_long(out):
    """Read the same many times, with a card that fails."""
    m = boot(out + "/diag.elf", out + "/diag.ldr")
    assert m.run(3000, lambda: m.dsp.running)
    m.run(50)
    with tempfile.TemporaryDirectory() as d:
        _insert(m, _disk(d, 32, "16", "8"))

        # Errors that are solved, a card that is silent for some time, and
        # other data without any error.
        m.w32(m.sym("g_diag_copy_limit"), 0x80000)

        def long():
            n = len(messages(m))
            m.call("_card_long", ms=60_000)
            m.run(200)
            return messages(m)[n:]

        text = long()
        assert "Card errors 0" in text and "!" not in text, text
        turn = iter(range(10**9))
        m.sd.flip = lambda hz: hz > 30_000_000 and next(turn) == 1500
        text = long()
        assert "37500 kHz 1 errors" in text and "!Card errors 1" in text, text
        assert "CMD18 0044 37500" in text and "lost" not in text, text
        turn = iter(range(10**9))

        def mute(hz):
            if next(turn) == 1500:
                m.sd.card.present = False
                m.after(3 * 300_000_000, lambda: setattr(m.sd.card, "present", True))
            return False

        m.sd.flip = mute
        text = long()
        assert " 1 lost, 2" in text and "lost" in text.split("CMD18")[-1], text
        assert "12500 kHz 0 errors" in text and "different" not in text, text
        m.sd.flip, get = None, m.sd.card.get
        turn = iter(range(10**9))
        m.sd.card.get = lambda b: b"\1" * 512 if next(turn) == 2500 else get(b)
        text = long()
        assert " 1 different" in text and "!Card errors 1" in text, text
        m.sd.card.get = get
    print("ok")


def main():
    m = boot(sys.argv[1] + "/diag.elf", sys.argv[1] + "/diag.ldr")
    m.flash = Flash(m)
    m.flash.data[:4] = b"TIPA"
    m.dsp.profile = 172032
    done = m.sym("g_diag_finished")
    with tempfile.TemporaryDirectory() as d:
        _put(m, _disk(d, 32, "16", "8"))
        shown = 0
        m.run(20)
        m.w32(m.sym("g_diag_copy_limit"), 0x40000)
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
    assert text in sent, "text by MIDI is not the same"
    check(text)
    errors = m.usb.errors + m.host.errors + m.sd.errors + m.spi1.errors + m.flash.errors
    assert not errors, errors[:4]
    assert m.gpio.level(7, 14)
    m.gpio.inputs[(7, 15)] = lambda: False
    m.run(50, lambda: not m.gpio.level(7, 14))
    assert not m.gpio.level(7, 14), "power button does nothing"
    print("ok")


if __name__ == "__main__":
    # The second needs functions that the optimised build does not have.
    tests = {"copy": test_copy, "long": test_long}
    main() if len(sys.argv) < 3 else tests[sys.argv[2]](sys.argv[1])
