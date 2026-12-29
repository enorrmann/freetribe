"""The launcher: list of the programs of the card, and how it starts them."""

import os
import re
import sys
import tempfile
import time
import traceback

from emu.flash import Flash
from test_boot import boot
from test_diag import check, messages
from test_kernel import _disk, _image, _put
from test_launch import HACKTRIBE, hacktribe, package, ready
from test_menu import pressed

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
ENTER, EXIT = 0x09, 0x0D
WIDTH = 21


def font():
    """Character of each pattern, normal and inverted."""
    text = open(ROOT + "/cpu/lib/UGUI/Fonts/font_6x8.c", encoding="latin1").read()
    rows = re.findall(r"^ *((?:0x[0-9A-Fa-f]{2},){8}) *//", text, re.M)
    glyphs = {}
    for k in range(32, 127):
        lines = [int(x, 16) for x in rows[k].strip(",").split(",")]
        columns = bytes(sum((lines[y] >> x & 1) << y for y in range(8)) for x in range(6))
        glyphs[columns] = chr(k), False
        glyphs[bytes(c ^ 0xFF for c in columns)] = chr(k), True
    return glyphs


GLYPHS = font()


def screen(m):
    """Rows of text. The marked one starts with `>`."""
    frame = m.mem(m.sym("g_frame_buffer_a"), 1024)
    if frame.count(0xFF) > 512:
        frame = bytes(x ^ 0xFF for x in frame)
    rows = []
    for y in range(8):
        cells = [GLYPHS.get(frame[128 * y + 6 * x :][:6], ("?", False)) for x in range(WIDTH)]
        text = "".join(c for c, _ in cells).rstrip()
        rows.append((">" if all(i for _, i in cells) else "") + text)
    return rows


def wait(m, text, ms=3000):
    until(m, lambda: any(text in r for r in screen(m)), ms)


def until(m, done, ms=3000):
    """Looks from time to time, reading the screen is slow."""
    end = m.ms() + ms
    while not done():
        assert m.ms() < end, (m.where(), screen(m), messages(m)[-200:])
        m.run(10)


def turn(m, value):
    m.uart0.rx += bytes([1, 0, 0, value & 0xFF, 0])
    m.run(15)


def press(m, button):
    for state in (1, 0):
        m.uart0.rx += bytes([0, button, state, 0, 0])
        m.run(15)


def start(out):
    m = boot(out + "/apps.elf", out + "/diag.ldr")
    m.flash = Flash(m)
    m.quantum = 3000
    return m


def names(m):
    return screen(m)[2:7]


def card(files, fat="16", folder="FREETRIBE"):
    with tempfile.TemporaryDirectory() as d:
        disk = _disk(d, 40 if fat == "32" else 32, fat, "1" if fat == "32" else "8")
        where = disk.folder("FREETR~1   ", long=folder) if folder else None
        for short, data, *more in files:
            disk.add(short, data, where, *more)
        return disk


def test_list(out):
    """Any card at any time, and only what can be a program."""
    m = start(out)
    assert m.sym("_stack") < 0xC1000000
    wait(m, "Insert a card")
    _put(m, card([], folder=None))
    wait(m, "No FREETRIBE folder")
    m.sd.card.present = False
    wait(m, "Insert a card")
    _put(m, card([]))
    wait(m, "Nothing in FREETRIBE")
    press(m, ENTER)
    turn(m, 1)
    assert names(m) == [""] * 5

    m.sd.card.present = False
    wait(m, "Insert a card")
    p = b"\xea" * 2000
    _put(m, card([
        ("WAVE2   BIN", p), ("NOTES   TXT", p), ("ZONTAR  BIN", p), ("_TRASH~1BIN", p, "._ZONTAR.BIN"),
        ("HIDDEN  BIN", p, None, 0x22), ("SUB     BIN", p, None, 0x10), ("POLYS~1 BIN", p, "Poly synth 2.bin"),
        ("LONGN~1 BIN", p, "A name that is longer than the screen.Bin"), ("BLINK   BIN", p),
        ("TOOLO~1 BIN", p, "x" * 60 + ".bin"), ("BIN        ", p), ("VIBETRIBBIN", p, "VIBETRIBE.BIN"),
    ], "32"))
    wait(m, "ENTER to start")
    full = ["A name that is longer", "BLINK", "Poly synth 2", "VIBETRIBE", "WAVE2", "ZONTAR"]
    assert names(m) == [">" + full[0], *full[1:5]], names(m)
    assert screen(m)[0].split() == ["FREETRIBE", "1/6"]
    turn(m, -1)
    assert names(m)[0] == ">" + full[0]
    for k in range(1, 6):
        turn(m, 1)
        assert ">" + full[k] in names(m) and screen(m)[0].split()[1] == f"{k + 1}/6", names(m)
    assert names(m) == [*full[1:5], ">" + full[5]]
    turn(m, 1)
    assert names(m)[4] == ">" + full[5]
    press(m, EXIT)
    wait(m, "1/6")
    m.sd.card.present = False
    wait(m, "Insert a card")
    assert names(m) == [""] * 5


def test_many(out):
    """More files than the list can have, not in order."""
    m = start(out)
    order = [(k * 37) % 120 for k in range(120)]
    _put(m, card([(f"APP{k:03}  BIN", b"\xea" * 16) for k in order]))
    wait(m, "1/100", 6000)
    table, size = m.sym("g_names"), 64
    assert [m.cstr(table + size * k) for k in range(100)] == [f"APP{k:03}.BIN" for k in range(100)]


def test_refused(out):
    """What is not a program does not start, and the list goes on."""
    m = start(out)
    disk = card([("A       BIN", b"KORG SYSTEM FILE" * 200), ("B       BIN", b"\xea" * 100), ("C       BIN", b""),
                 ("D       BIN", b"\xea" * 9000), ("E       BIN", b"\xea" * 5000)])
    c = {n: (c, o) for n, c, _, o in disk.entries(next(c for n, c, *_ in disk.entries() if n == "FREETRIBE"))}
    disk.next(c["D.BIN"][0], 0)  # Rest of the file is lost.
    disk.d[c["E.BIN"][1] + 28 : c["E.BIN"][1] + 32] = (0xF00001).to_bytes(4, "little")
    _put(m, disk)
    wait(m, "1/5")
    for k, text in enumerate(("Not a program", "Not a program", "Not a program", "Can not be read", "File is too large")):
        press(m, ENTER)
        wait(m, "Starting")
        wait(m, text)
        assert names(m)[k] == ">" + "ABCDE"[k]
        turn(m, 1)
        assert screen(m)[7] == "ENTER to start"
    m.gpio.inputs[(7, 15)] = lambda: False
    m.run(50, lambda: not m.gpio.level(7, 14))
    assert not m.gpio.level(7, 14), "power button does nothing"


def replaced(m, program):
    """Until the first instruction of the other program."""
    m.quantum = 200
    done = lambda: 0xC0000000 <= m.pc < 0xC0000100 and m.mem(0xC0000000, len(program)) == program
    assert m.run(8000, done), (m.where(), screen(m))
    m.quantum = 3000


def begin(out, *files):
    """Starts the first one. Returns the length of the text until then."""
    m = start(out)
    _put(m, card(files))
    wait(m, f"1/{len(files)}")
    assert messages(m).count("Welcome") == 1
    return m, len(messages(m))


def test_again(out):
    """A program that starts another one, twice."""
    apps = open(out + "/apps.bin", "rb").read()
    m, _ = begin(out, ("AGAIN   BIN", apps), ("OTHER   BIN", apps))
    for k in (2, 3):
        press(m, ENTER)
        until(m, lambda: messages(m).count("Welcome") == k, 6000)
        wait(m, "1/2", 5000)
        assert m.dsp.running and not m.dsp.errors, m.dsp.errors[:2]


def test_start(out):
    """Another program is in memory as it is in the card, and works."""
    diag = open(out + "/diag.bin", "rb").read()
    m, n = begin(out, ("VIBETR~1BIN", diag, "VIBETRIBE.BIN"))
    press(m, ENTER)
    replaced(m, diag)
    until(m, lambda: "Welcome" in messages(m)[n:] and "Tone" in messages(m)[n:], 9000)
    assert not [x for x in messages(m)[n:].splitlines() if x[:1] == "!" and "Clock" not in x], messages(m)[n:]
    errors = m.host.errors + m.sd.errors + m.spi1.errors + m.dsp.errors
    assert not errors, errors[:4]


def test_menu(out):
    """From the menu of hacktribe, as it will be installed."""
    read = lambda name: open(f"{out}/{name}", "rb").read()
    base = package.base_image(HACKTRIBE)
    vsb, _ = package.package(base, package.payload(read("launcher.bin"), read("apps.bin")), read("menu.bin"))
    m = hacktribe(out, vsb)
    # Names of the launcher, without changing what is in memory.
    code = m.mem(0xC0000000, 0x200000)
    m.load_elf(out + "/apps.elf")
    m.uc.mem_write(0xC0000000, code)
    _put(m, card([("BLINK   BIN", b"\xea" * 2000)]))
    ready(m)
    pressed(m)
    until(m, lambda: "Welcome" in messages(m), 8000)
    wait(m, "1/1", 5000)
    assert names(m)[0] == ">BLINK"


def main():
    out = sys.argv[1]
    jobs = {}
    for f in (test_list, test_many, test_refused, test_again, test_start, test_menu):
        pid = os.fork()
        if not pid:
            code, t = 1, time.time()
            try:
                f(out)
                print(f"  {f.__name__[5:]:10} ok, {time.time() - t:.0f} s", flush=True)
                code = 0
            except BaseException:
                print(f"  {f.__name__[5:]:10} FAILED\n{traceback.format_exc()}", flush=True)
            os._exit(code)
        jobs[pid] = f
    sys.exit(any([os.waitstatus_to_exitcode(os.waitpid(p, 0)[1]) for p in jobs]))


if __name__ == "__main__":
    main()
