#!/usr/bin/env python3
"""Send a program to the RAM of the Electribe over MIDI (TRS), and run it.

The device must be running hacktribe, dev branch or later. Nothing is written
to flash, the device starts as always after turning it off.

Uses e2sysex.py of hacktribe, which needs the Python package mido.
"""

import argparse
import logging
import sys
from pathlib import Path
from time import sleep, time

CHUNK = 256
WRITE_COMPLETE = 0x21
EXECUTE = 0x80000000  # Entry of the loader, which copies the program to SDRAM.
END = "End of report"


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
        left = (time() - start) / (i + 1) * (total - i - 1)
        print(f"\r{100 * (i + 1) // total:3} %, {left:3.0f} s left ", end="", flush=True)
    print()

    # First text of the program is the answer.
    answer = bytes(e2.execute_cpu_ram(EXECUTE)[1:-1])
    return answer.decode("ascii", "replace")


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
        Path(path).write_text(text)
        print(f"Saved in {path}")


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("image", type=Path, help="cpu.bin")
    p.add_argument("--hacktribe", type=Path, default=Path("../hacktribe"))
    p.add_argument("--in", dest="input", default="", help="MIDI port, asks if it is not given")
    p.add_argument("--out", dest="output", default="")
    p.add_argument("--report", metavar="FILE", help="save the text until the report ends")
    a = p.parse_args()

    if not a.image.is_file():
        sys.exit(f"{a.image} does not exist, build it first")
    scripts = a.hacktribe / "scripts"
    if not (scripts / "e2sysex.py").is_file():
        sys.exit(f"hacktribe is not in {a.hacktribe}, use --hacktribe")

    sys.path.insert(0, str(scripts))
    try:
        import mido
        from e2sysex import E2Sysex, syx_enc
    except ImportError as e:
        sys.exit(f"{e}. Install it with: pip install mido python-rtmidi")
    logging.basicConfig(level=logging.WARNING)

    e2 = E2Sysex(a.input or None, a.output or None)
    text = send(e2, mido, syx_enc, a.image.read_bytes())
    listen(e2, a.report, text)


if __name__ == "__main__":
    main()
