"""The real Meatloaf library: a C64 finds its devices and loads from them.

MEATLOAF_BUILD names the folder it was built in (default /tmp/build-ml), and
MEATLOAF_EXE the emulator for all the tests (default x64sc).
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_off import CONTENTS, make_media  # noqa: E402
from vice import HERE, Vice  # noqa: E402

LIBRARY = os.path.join(os.environ.get("MEATLOAF_BUILD", "/tmp/build-ml"),
                       "libmeatloaf.so")
EXE = os.environ.get("MEATLOAF_EXE", "x64sc")
PAL = 985248
READY = 5_000_000
NUMBERS = [4, 9, 10, 11, 12, 13, 14, 15, 29, 30]
LIST = "4,9-15,29,30"
NO_DRIVE = ("+drive8truedrive", "-drive8type", "0")


def contents(number):
    """The file TEST on the device with this number."""
    return bytes((i * 7 + number) & 0xFF for i in range(1024))


def build(folder, source):
    name = os.path.splitext(os.path.basename(source))[0]
    path = os.path.join(folder, name + ".prg")
    subprocess.run(["cl65", "-t", "c64", "-C", "c64-asm.cfg",
                    "-u", "__EXEHDR__", "-o", path,
                    shutil.copy(source, folder)], check=True)
    return path


def make_tap(path, name, start, data):
    """A tape with one program, as the Kernal's SAVE writes it."""
    short, medium, long = 0x30, 0x42, 0x56
    pulses = bytearray()

    def put(byte):
        pulses.extend((long, medium))
        bits = [byte >> i & 1 for i in range(8)]
        for bit in bits + [1 ^ sum(bits) & 1]:
            pulses.extend((medium, short) if bit else (short, medium))

    def block(content, leader):
        pulses.extend([short] * leader)
        check = 0
        for byte in content:
            check ^= byte
        for countdown in (0x89, 0x09):          # the block, and it again
            for i in range(9):
                put(countdown - i)
            for byte in content:
                put(byte)
            put(check)
            pulses.extend((long, short))
            pulses.extend([short] * 0x4F)

    header = bytes([3]) + start.to_bytes(2, "little")
    header += (start + len(data)).to_bytes(2, "little")
    block((header + name.ljust(16)).ljust(192), 0x6A00)
    block(data, 0x1A00)
    with open(path, "wb") as f:
        f.write(b"C64-TAPE-RAW\1\0\0\0" + len(pulses).to_bytes(4, "little"))
        f.write(pulses)


class Library(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        cls.folder = temporary.name
        cls.media = make_media(cls.folder)

    def vice(self, *args, devices=LIST, **more):
        self.assertTrue(os.path.exists(LIBRARY), "no " + LIBRARY)
        return Vice(["-meatloaflib", LIBRARY, "-meatloafdevices", devices,
                     "-meatloaf", *args], EXE, **more)

    def with_1541(self, *args, **more):
        return self.vice("-drive8type", "1541", "-8", self.media["d64"],
                         *args, **more)

    def command(self, v, text, answer="READY.", cycles=20_000_000):
        """Types a line on an empty screen and waits for what comes."""
        v.set_mem(0x0400, b" " * 1000)
        v.type("\n" + text + "\n")
        # The empty line brings nothing: READY. comes only from the command.
        return v.run_until_screen(answer, cycles)

    def assert_load_works(self, v, number):
        # A LOAD to $C000 moves the end of BASIC's program there, too.
        self.command(v, "NEW")
        v.set_mem(0xC000, bytes(1024))
        screen = self.command(v, 'LOAD"TEST",%d,1' % number)
        self.assertNotIn("ERROR", screen)
        self.assertEqual(contents(number), v.mem(0xC000, 1024),
                         "device %d" % number)

    def found(self, v):
        v.set_mem(0xC3FF, b"\0")
        v.set_mem(0x0400, b" " * 1000)
        v.load_prg(build(self.folder, os.path.join(HERE, "c64", "finddev.s")))
        self.assertTrue(v.run_until(lambda: v.mem(0xC3FF, 1) == b"\1",
                                    10_000_000), v.screen())
        v.run_until_screen("READY.", 100_000)
        return [i for i, b in enumerate(v.mem(0xC400, 31)) if b]


class Devices(Library):
    def test_c64_finds_all(self):
        with self.with_1541() as v:
            v.run_until_screen("READY.", READY)
            self.assertEqual(sorted(NUMBERS + [8]), self.found(v))

    def test_load_from_each(self):
        with self.with_1541() as v:
            v.run_until_screen("READY.", READY)
            for number in NUMBERS:
                self.assert_load_works(v, number)

    def test_all_numbers(self):
        """With no other device, Meatloaf can have every number."""
        with self.vice(*NO_DRIVE, devices="4-30") as v:
            v.run_until_screen("READY.", READY)
            self.assertEqual(list(range(4, 31)), self.found(v))
            self.assert_load_works(v, 8)

    def test_load_from_1541_still_works(self):
        with self.with_1541() as v:
            v.run_until_screen("READY.", READY)
            self.command(v, 'LOAD"FILE",8,1', cycles=60_000_000)
            self.assertEqual(CONTENTS, v.mem(0x2000, len(CONTENTS)))

    def test_taken_number_is_left_alone(self):
        """8 is on the list of both, and the drive has it."""
        with self.with_1541(devices="8,9") as v:
            v.run_until_screen("READY.", READY)
            self.assertEqual([8, 9], self.found(v))
            self.command(v, 'LOAD"FILE",8,1', cycles=60_000_000)
            self.assertEqual(CONTENTS, v.mem(0x2000, len(CONTENTS)))

    def test_status_and_missing_file(self):
        with self.with_1541() as v:
            v.run_until_screen("READY.", READY)
            v.type("10 OPEN15,9,15:INPUT#15,A,B$,C,D:PRINTA;B$;C;D:CLOSE15\n")
            self.assertIn("73 MEATLOAF 9 0  0", self.command(v, "RUN"))
            self.assertIn("?FILE NOT FOUND  ERROR",
                          self.command(v, 'LOAD"OTHER",9,1'))
            self.assertIn("62 FILE NOT FOUND 0  0", self.command(v, "RUN"))
            self.assertIn("73 MEATLOAF 9 0  0", self.command(v, "RUN"))
            self.assert_load_works(v, 9)

    def test_channel_that_is_not_open(self):
        """Without a name OPEN sends nothing. The channel has no data then:
        ST is 66, and not 0 as with the first byte of TEST."""
        program = ('10 OPEN2,9,2:GET#2,A$:S=ST:CLOSE2:PRINT"NONE"S:END\n'
                   '20 OPEN2,9,2,"TEST":GET#2,A$:PRINT"TEST"ST\n')
        with self.vice(*NO_DRIVE) as v:
            v.run_until_screen("READY.", READY)
            v.type(program)
            self.assertIn("NONE 66", self.command(v, "RUN"), "never opened")
            self.assertIn("TEST 0", self.command(v, "RUN20"))
            self.command(v, "CLOSE2")
            self.assertIn("NONE 66", self.command(v, "RUN"), "closed")
            self.assertIn("TEST 0", self.command(v, "RUN20"))
            v.reset(False)
            v.run_until_screen("READY.", READY)
            v.type(program)
            self.assertIn("NONE 66", self.command(v, "RUN"), "reset")


class Lines(Library):
    def test_srq_bytes(self):
        """Bytes as pulses on SRQ, read by the firmware's own C64 program."""
        receiver = os.path.join(HERE, "..", "firmware", "apps", "srq",
                                "srqrecv.s")
        with mock.patch.dict(os.environ, ML_TEST_SRQ="HELLO 123"), \
                self.vice(*NO_DRIVE) as v:
            v.run_until_screen("READY.", READY)
            v.load_prg(build(self.folder, receiver), run=False)
            # It goes out 1 second after the first ATN, which is this one.
            self.command(v, 'OPEN15,9,15,"X":RUN', "HELLO 123", 5_000_000)

    def test_datasette(self):
        """SRQ and the tape come in at the same input of the C64."""
        tape = os.path.join(self.folder, "test.tap")
        make_tap(tape, b"TAPE", 0xC000, contents(1))
        with self.vice(*NO_DRIVE, "-autostart", tape) as v:
            v.run_until_screen("FOUND TAPE", 60_000_000)
            self.assertTrue(v.run_until(
                lambda: v.mem(0xC000, 1024) == contents(1), 80_000_000),
                v.screen())
            v.run(1_000_000)
            self.assertNotIn("ERROR", v.screen())

    def test_bit_edges(self):
        """The sender's side of a byte, as in IECBusHandler.cpp,
        transmitIECByte(), for each bit:

            // signal "data not valid" (CLK=0)
            writePinCLK(LOW);
            // set bit on DATA line
            writePinDATA((data & 1)!=0);
            // hold for 80us
            if( !waitTimeout(80) ) return false;
            // signal "data valid" (CLK=1)
            writePinCLK(HIGH);
            // hold for 70us (60us is not enough for [two games])
            if( !waitTimeout(70) ) return false;
        """
        path = os.path.join(self.folder, "lines.log")
        with self.vice(*NO_DRIVE, "-meatloaflinelog", path) as v:
            v.run_until_screen("READY.", READY)
            self.assert_load_works(v, 9)
        clk_low = data_low = False
        fell = rose = changed = -1e9        # when CLK and DATA did
        low = 1e9                           # how long CLK was
        bits = []                           # (set-up, valid, value)
        with open(path) as f:
            for line in f:
                fields = line.split()
                now = int(fields[0]) * 1e6 / PAL
                pulls = int(fields[-1][1:], 16)         # Meatloaf's
                if bool(pulls & 4) != data_low:
                    data_low = not data_low
                    changed = now
                if bool(pulls & 2) != clk_low:
                    clk_low = not clk_low
                    if not clk_low:
                        rose = now
                        low = now - fell
                        setup = now - max(fell, changed)
                        value = not data_low
                    else:
                        fell = now
                        # CLK is low for over 200 us between two bytes.
                        if low < 150 and changed < rose:
                            bits.append((setup, now - rose, value))
        # Before the first byte the device takes over CLK: 80 us low, too.
        del bits[0]
        sent = b"\0\xC0" + contents(9)
        self.assertEqual(8 * len(sent), len(bits))
        self.assertEqual(sent, bytes(
            sum(bits[i + k][2] << k for k in range(8))
            for i in range(0, len(bits), 8)))
        for setup, valid, _ in bits:
            self.assertAlmostEqual(
                80, setup, delta=2, msg="us from CLK low or DATA to CLK high, "
                "see IECBusHandler::transmitIECByte()")
            self.assertAlmostEqual(
                70, valid, delta=2, msg="us from CLK high to CLK low, "
                "see IECBusHandler::transmitIECByte()")


class Again(Library):
    """Meatloaf starts again in the same library, with nothing left over."""

    def test_reset_during_load(self):
        with self.with_1541() as v:
            v.run_until_screen("READY.", READY)
            for power in (False, True):
                v.set_mem(0xC000, bytes(1024))
                self.command(v, 'LOAD"TEST",9,1', "LOADING")
                half = contents(9)[500:512]
                self.assertTrue(v.run_until(
                    lambda: v.mem(0xC000 + 500, 12) == half, 5_000_000))
                self.assertNotEqual(contents(9), v.mem(0xC000, 1024))
                v.reset(power)
                v.run_until_screen("READY.", READY)
                self.assert_load_works(v, 9)
                self.assertEqual(sorted(NUMBERS + [8]), self.found(v))

    def test_off_and_on(self):
        with self.with_1541() as v:
            v.run_until_screen("READY.", READY)
            for _ in range(3):
                self.assert_load_works(v, 9)
                v.set_resource("Meatloaf", 0)
                self.assertEqual([8], self.found(v))
                v.set_resource("Meatloaf", 1)
                self.assertEqual(sorted(NUMBERS + [8]), self.found(v))

    def test_off_during_a_load(self):
        """The lines are let go, and the 1541 is there as before."""
        with self.with_1541() as v:
            v.run_until_screen("READY.", READY)
            self.command(v, 'LOAD"TEST",9,1', "LOADING")
            v.run(200_000)
            v.set_resource("Meatloaf", 0)
            v.reset()
            v.run_until_screen("READY.", READY)
            self.command(v, 'LOAD"FILE",8,1', cycles=60_000_000)
            self.assertEqual(CONTENTS, v.mem(0x2000, len(CONTENTS)))
            v.set_resource("Meatloaf", 1)
            self.assert_load_works(v, 9)

    def test_pal_and_ntsc(self):
        """Another clock rate: the library is stopped and started, and is not
        loaded anew as it is when Meatloaf is switched off and on."""
        with self.with_1541() as v:
            v.run_until_screen("READY.", READY)
            self.assert_load_works(v, 9)
            for standard in (2, 1):
                v.set_resource("MachineVideoStandard", standard)
                v.run(100_000)
                v.run_until_screen("READY.", READY)
                self.assert_load_works(v, 9)

    def test_snapshot(self):
        path = os.path.join(self.folder, "snapshot")
        with self.with_1541() as v:
            v.run_until_screen("READY.", READY)
            v.save_snapshot(path)
            self.assert_load_works(v, 9)
            v.load_snapshot(path)
            self.assert_load_works(v, 10)


class Symbols(unittest.TestCase):
    def test_symbols(self):
        """VICE must see the seven functions, and nothing of Meatloaf's can
        get mixed up with its own."""
        header = os.path.join(HERE, "..", "ml_vice_api.h")
        with open(header) as f:
            wanted = set(re.findall(r"\b(ml_\w+)\(", f.read()))
        self.assertEqual(7, len(wanted), wanted)
        out = subprocess.run(["nm", "-D", "--defined-only", LIBRARY],
                             check=True, capture_output=True, text=True)
        self.assertEqual(wanted, {line.split()[-1].split("@")[0]
                                  for line in out.stdout.splitlines()})


if __name__ == "__main__":
    unittest.main()
