#!/usr/bin/env python3
"""Send a program to the RAM of the Electribe over MIDI (TRS), and run it.

The device must be running hacktribe, dev branch or later. Nothing is written
to flash, the device starts as always after turning it off.

There are three ways to start the program:

    load.py cpu.bin              with the SysEx loader of hacktribe
    load.py --launcher L cpu.bin as SYSTEM.VSB does, without installing it
    load.py --installed ...      run what SYSTEM.VSB installed

Uses e2sysex.py of hacktribe, which needs the Python package mido.
"""

import argparse
import logging
import sys
from pathlib import Path
from time import sleep, time

import package

CHUNK = 256
BLOCK = 2048  # Of those written while hacktribe runs, about one per second.
WRITE_COMPLETE = 0x21
EXECUTE = 0x80000000  # Entry of the loader, which copies the program to SDRAM.
END = "End of report"
TIMEOUT = 5  # Seconds without an answer.

HANDLER = 0xC0170848  # Of hacktribe, executes the address that it receives.
ALIAS = 0x4000000  # Same memory without cache, if the device has it there.


def send(e2, mido, syx_enc, code, wait=1):
    """Same steps as execute_freetribe.py of hacktribe."""
    e2.outport.send(mido.Message("sysex", data=e2.sysex_head + [0x58] + syx_enc(bytes(8))))
    sleep(wait)
    answer = e2.test_sysex_message([0x64, 0x01, 0x23, 0x45, 0x67])
    if list(answer[5:9]) != [0x76, 0x54, 0x32, 0x10]:
        sys.exit("The loader does not answer. Is it hacktribe, dev branch or later?")

    start, total = time(), -(-len(code) // CHUNK)
    for i in range(total):
        chunk = code[CHUNK * i : CHUNK * (i + 1)].ljust(CHUNK, b"\0")
        answer = e2.load_cpu_ram(chunk)
        if answer[5] != WRITE_COMPLETE:
            sys.exit(f"\nPart {i} was not accepted: {[hex(x) for x in answer]}")
        progress(i + 1, total, start)
    print()

    # First text of the program is the answer.
    answer = bytes(e2.execute_cpu_ram(EXECUTE)[1:-1])
    return answer.decode("ascii", "replace")


def patient(e2):
    """Answers end the program if they do not arrive, instead of blocking."""

    def response():
        end = time() + TIMEOUT
        while time() < end:
            message = e2.inport.poll()
            if message is None:
                sleep(0.001)
            elif message.type == "sysex":
                return message.bytes()
        sys.exit("\nThe device does not answer. Turn it off and on to start again.")

    e2.sysex_response = response


def progress(done, total, start):
    left = (time() - start) / done * (total - done)
    print(f"\r{100 * done // total:3} %, {left:3.0f} s left ", end="", flush=True)


def store(e2, stored, at):
    """Write launcher and program where SYSTEM.VSB would leave them."""
    # The device answered 0x26 to a last part that was shorter than the others,
    # and did not store it. What is added is what the empty part already has.
    size = BLOCK if -(-len(stored) // BLOCK) * BLOCK <= package.ZONE_SIZE else CHUNK
    stored = stored.ljust(-(-len(stored) // size) * size, b"\xff")

    for a in (0, len(stored) // 2 & ~0xFF, len(stored) - CHUNK):
        now = bytes(e2.read_cpu_ram(at + a, CHUNK))[:CHUNK]
        if now.strip(b"\xff") and now != stored[a : a + CHUNK]:
            sys.exit("That memory is in use. Turn the device off and on, then try again.")

    start = time()
    for a in range(0, len(stored), size):
        answer = e2.write_cpu_ram(at + a, stored[a : a + size])
        if len(answer) < 7 or answer[6] != WRITE_COMPLETE:
            sys.exit(f"\nPart {a // size} was not accepted: {[hex(x) for x in answer]}")
        progress(a + size, len(stored), start)
    print()


def launch(e2, hacktribe, stored, installed):
    """Use the launcher. Returns the first text of the program."""
    base = package.base_image(hacktribe)[package.HEADER :]
    at = HANDLER - package.BASE
    if bytes(e2.read_cpu_ram(HANDLER, 64))[:64] != base[at : at + 64]:
        sys.exit("The device does not run the hacktribe that this expects")

    # Without cache there is no doubt that the processor will execute it.
    direct = bytes(e2.read_cpu_ram(HANDLER + ALIAS, 64))[:64] == base[at : at + 64]
    zone = package.ZONE + (ALIAS if direct else 0)

    if not installed:
        store(e2, stored, zone)
        sleep(0 if direct else 2)

    if bytes(e2.read_cpu_ram(zone, 32))[:32] != stored[:32]:
        sys.exit("The device does not have this program" + (" installed" if installed else ""))

    answer = bytes(e2.execute_cpu_ram(package.ZONE))
    if answer[1] == 0x42:
        sys.exit("The program is damaged. hacktribe goes on, nothing has changed.")
    return answer[1:-1].decode("ascii", "replace")


def listen(e2, path, text):
    """Show text sent by the program. Ends with the report, or with Ctrl-C."""
    print(text, end="", flush=True)
    try:
        for message in e2.inport:
            if message.type != "sysex":
                continue
            part = "".join(chr(x) for x in message.data)
            text += part
            print(part, end="", flush=True)
            if path and END in part:
                break
    except KeyboardInterrupt:
        print()
    if path:
        Path(path).parent.mkdir(parents=True, exist_ok=True)
        Path(path).write_text(text)
        print(f"Saved in {path}")


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("image", type=Path, help="cpu.bin")
    p.add_argument("--hacktribe", type=Path, default=Path("../hacktribe"))
    p.add_argument("--in", dest="input", default="", help="MIDI port, asks if it is not given")
    p.add_argument("--out", dest="output", default="")
    p.add_argument("--launcher", type=Path, help="start as SYSTEM.VSB does")
    p.add_argument("--installed", action="store_true", help="it is already in the device")
    p.add_argument("--report", metavar="FILE", help="save the text until the report ends")
    a = p.parse_args()

    if not a.image.is_file():
        sys.exit(f"{a.image} does not exist, build it first")
    scripts = a.hacktribe / "scripts"
    if not (scripts / "e2sysex.py").is_file():
        sys.exit(f"hacktribe is not in {a.hacktribe}, use --hacktribe")

    stored = None
    if a.installed and not a.launcher:
        sys.exit("--installed needs --launcher")
    if a.launcher:
        try:
            stored = package.payload(a.launcher.read_bytes(), a.image.read_bytes())
            package.base_image(a.hacktribe)
        except (OSError, package.Refused) as e:
            sys.exit(str(e))

    sys.path.insert(0, str(scripts))
    try:
        import mido
        from e2sysex import E2Sysex, syx_enc
    except ImportError as e:
        sys.exit(f"{e}. Install it with: pip install mido python-rtmidi")
    logging.basicConfig(level=logging.WARNING)

    e2 = E2Sysex(a.input or None, a.output or None)
    patient(e2)
    if stored:
        text = launch(e2, a.hacktribe, stored, a.installed)
    else:
        text = send(e2, mido, syx_enc, a.image.read_bytes())
    listen(e2, a.report, text)


if __name__ == "__main__":
    main()
