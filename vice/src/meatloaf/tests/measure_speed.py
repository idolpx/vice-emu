"""How fast VICE is with Meatloaf, and how much of a processor it takes.

    python3 measure_speed.py [--seconds 5] [--rounds 5]

Prints the table of ../README.md. Warp is the speed without a limit, as a
multiple of a real C64, and the processor share is at normal speed. Every case
is measured once in each round, and the table has the medians, with the lowest
and highest in brackets. Nothing else should run on the computer meanwhile.
The display and sound are off, so VICE itself takes more in real use.
"""

import argparse
import os
import platform
import re
import statistics
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_devices import EXE, LIBRARY, PAL, READY  # noqa: E402
from test_off import make_media  # noqa: E402
from vice import Vice  # noqa: E402

ON = ["-meatloaflib", LIBRARY, "-meatloafdevices", "9,30", "-meatloaf"]
IEC_DEVICE = ["+drive11truedrive", "-busdevice11", "-devicebackend11", "1",
              "-fs11", "{folder}"]
# A LOAD inside a program starts the program again, so this never ends.
LOAD = '10 LOAD"%s",%d,1\nRUN\n'
FROM_1541 = ("FILE", 8), 0x2000         # file, and where it goes
FROM_MEATLOAF = ("TEST", 9), 0xC000

# Name, options, what is loaded. All have a 1541 on 8.
CASES = [
    ("Off, idle", [], None),
    ("On, idle", ON, None),
    ("Off, idle, IEC device on 11", IEC_DEVICE, None),
    ("On, idle, IEC device on 11", ON + IEC_DEVICE, None),
    ("Off, `LOAD` from the 1541", [], FROM_1541),
    ("On, `LOAD` from the 1541", ON, FROM_1541),
    ("On, `LOAD` from Meatloaf", ON, FROM_MEATLOAF),
    ("On, `LOAD` from Meatloaf, IEC device on 11", ON + IEC_DEVICE,
     FROM_MEATLOAF),
]


def cpu_seconds(pid):
    """What all threads of the process have used (Linux: see man
    clock_getcpuclockid)."""
    return time.clock_gettime((~pid << 3) | 2)


def measure(v, seconds):
    """Runs freely. Returns (speed, share): C64 = 1, one processor = 1."""
    v.resume()
    time.sleep(0.5)                 # VICE finds its pace again
    v.stop()
    cycles, cpu, start = v.cycles(), cpu_seconds(v.pid), time.monotonic()
    v.resume()
    time.sleep(seconds)
    v.stop()
    wall = time.monotonic() - start
    return ((v.cycles() - cycles) / PAL / wall,
            (cpu_seconds(v.pid) - cpu) / wall)


def measure_case(args, load, media, seconds):
    """(warp speed, normal speed, processor share at normal speed)"""
    args = ["-drive8type", "1541", "-8", media["d64"]] + [
        a.format(**media) for a in args]
    found = []
    for pace in ("-warp", "+warp"):
        with Vice(args + [pace], EXE) as v:
            v.run_until_screen("READY.", READY)
            if load:
                file, start = load
                v.set_mem(start, bytes(16))
                v.type(LOAD % file)
                if not v.run_until(lambda: any(v.mem(start, 16)),
                                   20_000_000):
                    raise RuntimeError(v.screen())
            else:
                v.run(3_000_000)
            found.append(measure(v, seconds))
            if "ERROR" in v.screen():
                raise RuntimeError(v.screen())
    (warp, _), (speed, share) = found
    return warp, speed, share


def processor():
    with open("/proc/cpuinfo") as f:
        name = re.search(r"^model name\s*: (.*)$", f.read(), re.M)
    return "%s, %d threads, %s" % (name[1] if name else platform.machine(),
                                   os.cpu_count(), platform.platform())


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--seconds", type=float, default=5)
    parser.add_argument("--rounds", type=int, default=5)
    options = parser.parse_args()
    results = {name: [] for name, _, _ in CASES}
    with tempfile.TemporaryDirectory() as folder:
        media = make_media(folder)
        for i in range(options.rounds):
            for name, args, load in CASES:
                results[name].append(
                    measure_case(args, load, media, options.seconds))
                print("round %d: %s: %s" % (i + 1, name, results[name][-1]),
                      file=sys.stderr, flush=True)
    print(processor() + "\n")
    print("| Meatloaf | Warp | Speed | Processor at normal speed |")
    print("|---|---|---|---|")
    for name, rounds in results.items():
        warp, speed, share = (
            (statistics.median(x), min(x), max(x)) for x in zip(*rounds))
        print("| %s | %.1f (%.1f to %.1f) | %.0f%% | %.1f%% (%.1f to %.1f) |"
              % ((name,) + warp + (100 * speed[0],)
                 + tuple(100 * x for x in share)))


if __name__ == "__main__":
    main()
