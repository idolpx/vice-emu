"""The serial bus must behave as in VICE without Meatloaf while Meatloaf is off.

    python3 test_off.py             the tests
    python3 test_off.py --record    record baseline/ again (see README.md)
    python3 test_off.py --trace 1541 > file     every access of one case
"""

import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vice import HERE, Vice, c1541  # noqa: E402

BLOCKS = 20
CONTENTS = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(BLOCKS * 254 - 2))
WHOLE = 1000        # accesses at the start that a baseline has in full
CHUNK = 1000        # accesses behind each checksum after them

# Name, VICE options, devices to load from. {d64} and the others are made by
# make_media(). A virtual device answers through patches in the Kernal.
CASES = [
    ("1541", ["-drive8type", "1541", "-8", "{d64}"], [8]),
    ("1571-1581", ["-drive8type", "1571", "-8", "{d64}",
                   "-drive9type", "1581", "-9", "{d81}"], [8, 9]),
    ("1541-on-9", ["+drive8truedrive", "-drive9type", "1541",
                   "-drive9truedrive", "-9", "{d64}"], [9]),
    ("iec-device-10", ["+drive8truedrive", "+drive10truedrive",
                       "-busdevice10", "-devicebackend10", "1",
                       "-fs10", "{folder}"], [10]),
    ("virtual", ["+drive8truedrive", "-trapdevice8", "-8", "{d64}"], [8]),
]

TRACE = re.compile(
    r"^\.C:([0-9a-f]{4})  (?:[0-9A-F]{2} )+ +(.*?) +- "
    r"(A:\S+ X:\S+ Y:\S+) SP:\S+ (\S+) +(\d+)$")


def make_media(folder):
    """The same file on a disk image of each kind, and in a folder."""
    paths = {"folder": os.path.join(folder, "files")}
    os.mkdir(paths["folder"])
    source = os.path.join(paths["folder"], "file")
    with open(source, "wb") as f:
        f.write(b"\x00\x20" + CONTENTS)
    for kind in ("d64", "d81"):
        paths[kind] = os.path.join(folder, "test." + kind)
        c1541("-format", "test,01", kind, paths[kind],
              "-attach", paths[kind], "-write", source, "file")
    return paths


def build_program(folder, devices):
    """load.s for one or two devices, as a PRG."""
    path = os.path.join(folder, "load.prg")
    defines = []
    for name, device in zip(("FIRST", "SECOND"), devices):
        defines += ["--asm-define", "%s=%d" % (name, device)]
    subprocess.run(
        ["cl65", "-t", "c64", "-C", "c64-asm.cfg", "-u", "__EXEHDR__"]
        + defines + ["-o", path, os.path.join(folder, "load.s")], check=True)
    return path


def record_bus(vice_args, program, devices=(8,)):
    """Runs a program made from load.s for these devices, checks what it
    loaded, and returns every access to $DD00, one line each, such as

        2216463 ee97 LDA $DD00 A:97 X:01 Y:04 N.-B.I.C

    which is: cycle, address of the instruction, the instruction, then the
    registers and flags after it. A is the value read or written. After
    CMP $DD00 a Z says that the value read was A."""
    with Vice(vice_args) as v:
        v.run_until_screen("READY.", 5_000_000)
        v.set_mem(0xC000, bytes(0x100))
        v.load_prg(program, run=False)
        trace = v.trace(0xDD00)
        v.type("RUN\n")
        if not v.run_until(lambda: v.mem(0xC000, 1) == b"\1", 60_000_000,
                           500_000):
            raise AssertionError("the program did not end:\n" + v.screen())
        v.end_trace(trace)
        for i, device in enumerate(devices):
            carry, _, status = v.mem(0xC001 + 3 * i, 3)
            if carry or status != 0x40:
                raise AssertionError("LOAD from %d: carry %d, status $%02x\n%s"
                                     % (device, carry, status, v.screen()))
            if v.mem(0x2000 * (i + 1), len(CONTENTS)) != CONTENTS:
                raise AssertionError("LOAD from %d: wrong data" % device)
        return read_trace(v.monitor_log)


def read_trace(text):
    """The accesses in the monitor's output. A "#1 (Trace" line announces
    each, and the instruction follows. Other instructions in there are where
    the machine stood between two calls."""
    found, announced = [], False
    for line in text.splitlines():
        if line.startswith("#"):
            announced = "(Trace" in line
        elif announced:
            announced = False
            match = TRACE.match(line)
            if not match:
                raise AssertionError("unknown trace line: %r" % line)
            address, instruction, registers, flags, cycle = match.groups()
            found.append(" ".join((cycle, address, instruction, registers,
                                   flags)))
    return found


def condense(accesses):
    """What a baseline holds: the first WHOLE accesses as they are, then for
    every CHUNK more a line with its first access and a checksum of them all."""
    lines = accesses[:WHOLE]
    for i in range(WHOLE, len(accesses), CHUNK):
        part = accesses[i:i + CHUNK]
        digest = hashlib.sha256("\n".join(part).encode("ascii")).hexdigest()
        lines.append("accesses %d-%d from cycle %s sha256 %s" % (
            i + 1, i + len(part), part[0].split()[0], digest[:16]))
    lines.append("%d accesses" % len(accesses))
    return lines


def baseline_path(name):
    return os.path.join(HERE, "baseline", name + ".log")


def read_baseline(name):
    with open(baseline_path(name), encoding="ascii") as f:
        return f.read().splitlines()


def record_case(args, devices):
    with tempfile.TemporaryDirectory(prefix="vice-media-") as folder:
        media = make_media(folder)
        # A copy, as cl65 leaves its object file beside the source.
        shutil.copy(os.path.join(HERE, "load.s"), folder)
        return record_bus([a.format(**media) for a in args],
                          build_program(folder, devices), devices)


def first_difference(name, accesses):
    """None, or a text that says where the recording leaves the baseline."""
    wanted, got = read_baseline(name), condense(accesses)
    if wanted == got:
        return None
    at = next((i for i, (a, b) in enumerate(zip(wanted, got)) if a != b),
              min(len(wanted), len(got)))
    handle, path = tempfile.mkstemp(".log", "bus-%s-" % name)
    with open(handle, "w", encoding="ascii") as f:
        f.write("\n".join(accesses) + "\n")
    return ("%s: the bus differs from unchanged VICE\n  baseline: %s\n"
            "  now:      %s\nEvery access of this run is in %s"
            % (name, "".join(wanted[at:at + 1]), "".join(got[at:at + 1]),
               path))


class Off(unittest.TestCase):
    def test_boots_to_ready(self):
        with Vice() as v:
            self.assertIn("READY.", v.run_until_screen("READY.", 5_000_000))

    def test_bus_is_unchanged(self):
        for name, args, devices in CASES:
            with self.subTest(name):
                difference = first_difference(name, record_case(args, devices))
                if difference:
                    self.fail(difference)


def record():
    os.makedirs(os.path.join(HERE, "baseline"), exist_ok=True)
    for name, args, devices in CASES:
        accesses = record_case(args, devices)
        with open(baseline_path(name), "w", encoding="ascii") as f:
            f.write("\n".join(condense(accesses)) + "\n")
        print("%s: %d accesses" % (name, len(accesses)))


if __name__ == "__main__":
    if sys.argv[1:] == ["--record"]:
        record()
    elif sys.argv[1:2] == ["--trace"] and len(sys.argv) == 3:
        cases = {name: rest for name, *rest in CASES}
        if sys.argv[2] not in cases:
            sys.exit("no case %r. There are: %s" % (sys.argv[2],
                                                    ", ".join(cases)))
        print("\n".join(record_case(*cases[sys.argv[2]])))
    else:
        unittest.main()
