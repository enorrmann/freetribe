"""Scheduler. Programs are in app/rtos.c and app/rtos_random.c."""

import hashlib
import os
import random
import struct
import sys

__all__ = [
    "test_rtos_random", "test_rtos_api", "test_rtos_time", "test_rtos_stress",
    "test_rtos_cost",
]

HERE = os.path.dirname(os.path.abspath(__file__))
EXPECTED = os.path.join(HERE, "reference", "expected.txt")
TICKS = 1000


def _start(m):
    if "g_reference_main" not in m.symbols:
        m.call("vTaskStartScheduler")


def _run(m, name, *args, ms=5000):
    line = m.sym("g_assert_line")
    try:
        r = m.call(name, *args, ms=ms)
    except Exception as e:
        if m.u32(line):
            where = m.cstr(m.u32(m.sym("g_assert_file")))
            raise AssertionError(f"assert in {where}:{m.u32(line)}") from e
        raise
    assert r == 0, f"{name} failed in line {r}"
    assert not m.u32(m.sym("g_failed")), f"task failed, {m.u32(m.sym('g_failed'))}"


def random_log(m, seed):
    """What each task did, and when."""
    _run(m, "rtos_random", seed, TICKS, ms=100_000)
    n = m.u32(m.sym("g_random_events"))
    d = m.mem(m.sym("g_test_buffer"), 8 * n)
    return [struct.unpack_from("<HBBI", d, 8 * i) for i in range(n)], d


def stop_time(m):
    """Program makes the interrupt of the timer by itself."""
    m.bus_write(0x01C20020, 0, 4)


def test_rtos_random(m):
    """Does exactly the same as the original FreeRTOS."""
    _start(m)
    stop_time(m)
    for s in open(EXPECTED):
        seed, n, digest = s.split()
        e, d = random_log(m, int(seed))
        assert len(e) == int(n) and hashlib.sha256(d).hexdigest() == digest, seed


def test_rtos_api(m):
    _start(m)
    names = ["tasks", "context", "mutex"]
    if "g_reference_main" not in m.symbols:
        names += ["lists", "sections", "mutex_chain", "overflow"]
    for name in names:
        _run(m, "rtos_" + name)


def test_rtos_time(m):
    _start(m)
    _run(m, "rtos_time")


def test_rtos_stress(m):
    _start(m)
    for seed in range(4):
        m.random = random.Random(seed)
        m.quantum = (3000, 700, 5000, 200)[seed]
        _run(m, "rtos_stress", 120 if seed < 3 else 40)
        _run(m, "rtos_context")
    m.random, m.quantum = None, 3000


def test_rtos_cost(m):
    """Instructions, not counting those of interrupts."""
    import unicorn

    _start(m)
    stop_time(m)
    points = []
    probe = m.sym("rtos_probe")

    def block(uc, a, size, u):
        m.instructions += size // 4
        if a == probe:
            points.append((uc.reg_read(unicorn.arm_const.UC_ARM_REG_R0),
                           m.instructions))

    m.uc.ctl_flush_tb()  # Code that has already run would not be counted.
    m.uc.hook_add(unicorn.UC_HOOK_BLOCK, block)
    _run(m, "rtos_cost")

    last = points[-5:]
    assert [p for p, _ in last] == [0, 1, 2, 3, 4], last
    t = [n for _, n in last]
    empty = t[1] - t[0]
    wake, back, mutex = (b - a - empty for a, b in zip(t[1:], t[2:]))
    print(f"           notify and switch {wake}, wait and switch {back}, "
          f"mutex take and give {mutex} instructions", flush=True)
    if "g_reference_main" not in m.symbols:
        assert wake < 300 and back < 220 and mutex < 250


def _reference():
    """Write expected results, from a build with the original FreeRTOS."""
    from emu.flash import Flash
    from test_boot import boot

    d = sys.argv[1]
    m = boot(os.path.join(d, "reference.elf"), os.path.join(d, "dsp.ldr"))
    m.flash = Flash(m)
    current, main = m.sym("pxCurrentTCB"), m.sym("g_reference_main")
    assert m.run(4000, lambda: m.u32(main) and m.in_main()
                 and m.u32(current) == m.u32(main))

    for f in (test_rtos_api, test_rtos_time, test_rtos_stress, test_rtos_cost):
        pid = os.fork()
        if not pid:
            f(m)
            print(f"  original {f.__name__[5:]:14} ok", flush=True)
            os._exit(0)
        assert os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]) == 0

    stop_time(m)
    with open(EXPECTED, "w") as out:
        for seed in range(1, 31):
            e, data = random_log(m, seed)
            out.write(f"{seed} {len(e)} {hashlib.sha256(data).hexdigest()}\n")
    print("  written", EXPECTED)


if __name__ == "__main__":
    _reference()
