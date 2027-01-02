"""The console's "iec scan" finds the devices of VICE, and who has a number.

Set MEATLOAF_BUILD and MEATLOAF_EXE as for test_devices.py.
"""

import collections
import os
import re
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_devices import NO_DRIVE, READY, Library, contents  # noqa: E402
from test_off import CONTENTS  # noqa: E402
from vice import Console  # noqa: E402

NOTHING = "No physical IEC devices discovered."
CONFLICT = "conflicting"
# Cycles from "iec scan" to the C64's LOAD at which a scan that probes each
# number only once finds a device that is not there, or nothing at all.
BEGINS = (175_000, 247_500, 310_000, 1_000, 22_000, 49_000)

Found = collections.namedtuple("Found", "kind status type")


def parse_scan(text):
    """{number: Found(...)} from the answer to "iec scan"."""
    found = {}
    number = None
    for line in text.splitlines():
        device = re.match(r" #(\d+) *:  (\S+) *(.*)$", line)
        drive = re.match(r" +type\[(.*)\]$", line)
        if device:
            number = int(device[1])
            found[number] = Found(device[2], device[3], None)
        elif drive:
            found[number] = found[number]._replace(type=drive[1])
    return found


class Scans(Library):
    def iec_device(self, number):
        """VICE's own device without a processor, for a folder."""
        return ("+drive%dtruedrive" % number, "-busdevice%d" % number,
                "-devicebackend%d" % number, "1",
                "-fs%d" % number, self.media["folder"])

    def start(self, *args, devices="30", **more):
        return self.vice("-meatloaftcp", 0, *args, devices=devices, **more)

    def start_1541(self, *args, **more):
        return self.start("-drive8type", "1541", "-8", self.media["d64"],
                          *args, **more)

    def after_access(self, v):
        """Until the Kernal uses the bus it holds CLK low."""
        v.run_until_screen("READY.", READY)
        self.command(v, 'LOAD"$",8')

    def assert_vice_load(self, v, number):
        """The long file from a disk or folder of VICE."""
        self.command(v, "NEW")
        v.set_mem(0x2000, bytes(len(CONTENTS)))
        screen = self.command(v, 'LOAD"FILE",%d,1' % number,
                              cycles=60_000_000)
        self.assertNotIn("ERROR", screen)
        self.assertEqual(CONTENTS, v.mem(0x2000, len(CONTENTS)))


class Scan(Scans):
    def test_scan_finds_vice_devices(self):
        with self.start_1541(
                "-drive9type", "1571", "-9", self.media["d64"],
                "-drive10type", "1581", "-10", self.media["d81"],
                *self.iec_device(11)) as v:
            self.after_access(v)
            text = v.console("iec scan")
            found = parse_scan(text)
            self.assertEqual({8, 9, 10, 11}, set(found), text)
            self.assertEqual({8: "1541", 9: "1571", 10: "1581"},
                             {n: found[n].type for n in (8, 9, 10)}, text)
            self.assertNotIn("failure", text)
            self.assertNotIn(CONFLICT, text)

    def test_scan_every_drive_type(self):
        # What the drive says of itself, and the type Meatloaf takes it for. It
        # does not know a 1540. A 1542 has the ROM of a 1541.
        for kind, media, status, name in (
                ("1540", "d64", "CBM DOS V2.6 V170", "unknown"),
                ("1541", "d64", "CBM DOS V2.6 1541", "1541"),
                ("1542", "d64", "CBM DOS V2.6 1541", "1541"),
                ("1570", "d64", "CBM DOS V3.0 1570", "1571"),
                ("1571", "d64", "CBM DOS V3.0 1571", "1571"),
                ("1581", "d81", "COPYRIGHT CBM DOS V10 1581", "1581")):
            with self.subTest(kind=kind), self.start(
                    "-drive8type", kind, "-8", self.media[media]) as v:
                v.run_until_screen("READY.", READY)
                # A 1540 is too fast for a C64 to load from.
                self.command(v, "OPEN1,30,15:CLOSE1")
                text = v.console("iec scan 8 8")
                found = parse_scan(text)
                self.assertEqual([8], list(found), text)
                self.assertEqual(
                    Found("drive", "73,%s,00,00" % status, name), found[8],
                    text)
                self.assertNotIn("failure", text)

    def test_scan_after_power_on(self):
        with self.start_1541() as v:
            v.run_until_screen("READY.", READY)
            text = v.console("iec scan")
            self.assertIn("The scan was not run: "
                          "the bus is not idle (CLK is held low)", text)
            self.assertNotIn(NOTHING, text)

    def test_scan_while_data_is_low(self):
        """Held by the C64. Then no device can be told from another."""
        with self.start_1541() as v:
            self.after_access(v)
            self.command(v, "POKE56576,PEEK(56576)OR32")
            text = v.console("iec scan")
            self.assertIn("The scan was not run: the bus is not idle "
                          "(DATA is held low). Lines: ATN[1] CLK[1] DATA[0]",
                          text)
            self.assertNotIn(NOTHING, text)
            self.command(v, "POKE56576,PEEK(56576)AND223")
            self.assertEqual([8], list(parse_scan(v.console("iec scan"))))

    def test_scan_frees_data(self):
        """A drive that holds DATA until it sees ATN: the scan gives it one
        pulse, and then finds it."""
        program = bytes((0x78,                  # SEI
                         0xA9, 0x02,            # LDA #2    DATA
                         0x8D, 0x00, 0x18,      # STA $1800
                         0x2C, 0x00, 0x18,      # BIT $1800 until ATN
                         0x10, 0xFB,            # BPL *-3
                         0xA9, 0x00,            # LDA #0
                         0x8D, 0x00, 0x18,      # STA $1800
                         0x58, 0x60))           # CLI, RTS
        with self.start_1541() as v:
            self.after_access(v)
            self.command(v, "NEW")
            v.type("10 FORI=1TO%d:READA:A$=A$+CHR$(A):NEXT:OPEN15,8,15\n"
                   % len(program))
            v.type("20 PRINT#15,\"M-W\"CHR$(0)CHR$(5)CHR$(%d)A$\n"
                   % len(program))
            v.type("30 PRINT#15,\"M-E\"CHR$(0)CHR$(5)\n")
            v.type("40 DATA%s\n" % ",".join(map(str, program)))
            self.command(v, "RUN")
            v.run(100_000)
            self.assertEqual(0, v.mem(0xDD00, 1, "io")[0] & 0x80, "DATA")
            text = v.console("iec scan 8 8")
            self.assertEqual("1541", parse_scan(text)[8].type, text)

    def test_scan_nothing(self):
        with self.start(*NO_DRIVE) as v:
            self.after_access(v)
            self.assertIn(NOTHING, v.console("iec scan"))

    def test_scan_ten_times(self):
        with self.start_1541("-drive9type", "1581", "-9", self.media["d81"],
                             devices="10,30") as v:
            self.after_access(v)
            first = v.console("iec scan")
            self.assertEqual({8, 9}, set(parse_scan(first)), first)
            for _ in range(9):
                self.assertEqual(first, v.console("iec scan"))
            self.assert_vice_load(v, 8)
            self.assert_load_works(v, 10)

    def test_scan_at_any_time_after_a_load(self):
        """A drive is found wherever it is in its own loop."""
        with self.start_1541() as v:
            self.after_access(v)
            for wait in range(0, 1_500_000, 73_001):
                self.command(v, 'LOAD"$",8')
                v.run(wait + 1)
                text = v.console("iec scan 8 8")
                self.assertEqual("1541", parse_scan(text)[8].type,
                                 "%d cycles after it: %s" % (wait, text))

    def test_scan_during_c64_load(self):
        """It waits for the end of the LOAD and does not get into its way.
        After 10 seconds it gives up, and says why."""
        with self.start_1541(devices="9,30") as v:
            self.after_access(v)
            for number, name, at, data in (
                    (8, "FILE", 0x2000, CONTENTS),
                    (9, "TEST", 0xC000, contents(9))):
                # Until the LOAD is over before the scan begins.
                wait, over, answers = 1, False, []
                while not over:
                    with self.subTest(number=number, wait=wait), \
                            Console(v) as console:
                        console.until()
                        self.command(v, "NEW")
                        v.set_mem(at, bytes(len(data)))
                        self.command(v, 'LOAD"%s",%d,1' % (name, number),
                                     "SEARCHING")
                        v.run(wait)
                        over = "READY." in v.screen()
                        console.send("iec scan 8 9\r\n")
                        text = console.until()
                        answers.append(list(parse_scan(text)))
                        if not answers[-1]:
                            self.assertIn("(a transfer is running)", text)
                        screen = v.run_until_screen("READY.", 60_000_000)
                        self.assertNotIn("ERROR", screen)
                        self.assertEqual(data, v.mem(at, len(data)))
                    wait += 1_234_567 if number == 8 else 123_457
                    self.assertLess(wait, 60_000_000)
                # Once it is short enough, every scan finds the drive.
                first = answers.index([8])
                self.assertEqual([[8]] * (len(answers) - first),
                                 answers[first:])
                self.assertEqual(number == 8, first > 0, answers)

    def test_c64_begins_during_the_scan(self):
        """The C64 pulls the lines as a device would, or spoils the answer of
        the drive. So the scan must not believe all it sees."""
        for wait in BEGINS:
            with self.subTest(wait=wait), \
                    self.start_1541(devices="9,11,17,22") as v:
                self.after_access(v)
                v.run(1_000_000)
                with Console(v) as console:
                    console.until()
                    console.send("iec scan\r\n")
                    v.run(wait)
                    v.type('LOAD"$",8\n')
                    text = console.until()
                # Nothing is right only if the scan says that it was not run.
                self.assertNotIn(NOTHING, text)
                self.assertLessEqual(set(parse_scan(text)), {8}, text)
                self.assertNotIn(CONFLICT, text)

    def test_scan_stops_when_the_c64_loads(self):
        """The C64 begins while a printer is probed. The scan waits 10 seconds
        for the end of the LOAD, and must then leave it alone."""
        for wait in (0, 4_600, 9_200):
            with self.subTest(wait=wait), \
                    self.start_1541("-busdevice4", "-devicebackend4", "1") as v:
                self.after_access(v)
                self.command(v, "NEW")
                v.set_mem(0x2000, bytes(len(CONTENTS)))
                v.type('LOAD"FILE",8,1')
                v.run(1_000_000)
                with Console(v) as console:
                    console.until()
                    console.send("iec scan\r\n")
                    v.run(wait)
                    v.type("\n")
                    text = console.until()
                self.assertRegex(text, "was not run|stopped early")
                v.run_until_screen("LOADING\nREADY.", 60_000_000)
                self.assertEqual(CONTENTS, v.mem(0x2000, len(CONTENTS)))

    def hang(self, v, number):
        """Makes the 1541 stop for good when it gets "UI"."""
        program = bytes((0x78,                  # SEI
                         0xA9, 0x00,            # LDA #0    lets go of DATA
                         0x8D, 0x00, 0x18,      # STA $1800
                         0x4C, 0x06, 0x05))     # JMP *
        self.command(v, "NEW")
        v.type("10 FORI=1TO%d:READA:A$=A$+CHR$(A):NEXT:OPEN15,%d,15\n"
               % (len(program), number))
        v.type('20 PRINT#15,"M-W"CHR$(0)CHR$(5)CHR$(%d)A$\n' % len(program))
        v.type('30 PRINT#15,"M-W"CHR$(101)CHR$(0)CHR$(2)CHR$(0)CHR$(5)\n')
        v.type('40 CLOSE15:DATA%s\n' % ",".join(map(str, program)))
        self.command(v, "RUN")
        v.run(1_000_000)

    def test_scan_names_a_drive_that_hangs(self):
        """It still pulls DATA while ATN is low, so no other device gets a byte
        after that. A 1541 on 8 then holds DATA and ends the scan."""
        for other, first, found, says in (
                ("1541", 8, [8], "stopped early"),
                ("1541", 9, [], "was not run"),
                ("0", 9, [], NOTHING)):
            with self.subTest(other=other, first=first), self.start(
                    "-drive8type", other,
                    "-drive9type", "1541", "-9", self.media["d64"]) as v:
                self.after_access(v)
                self.hang(v, 9)
                with Console(v) as console:
                    console.until()
                    console.send("iec scan %d 12\r\n" % first)
                    text = console.until(timeout=120)
                self.assertEqual(found, list(parse_scan(text)), text)
                self.assertRegex(
                    text, r" #9 : answered once, then not again\r\n"
                    r" +\S.*Lines at the failure: ATN\[")
                self.assertIn(says, text)

    def test_scan_finds_a_printer(self):
        """It has no status to show, and nothing is printed on it."""
        paper = os.path.join(self.folder, "paper")
        with self.start_1541("-busdevice4", "-devicebackend4", "1",
                             "-pr4drv", "ascii", "-pr4output", "text",
                             "-pr4txtdev", "0", "-prtxtdev1", paper) as v:
            self.after_access(v)
            text = v.console("iec scan")
            found = parse_scan(text)
            self.assertEqual([4, 8], list(found), text)
            self.assertEqual(Found("printer", "", None), found[4], text)
            v.run(1_000_000)
            self.assertNotIn("Auto-opening printer", v.log)
            self.assertFalse(os.path.exists(paper))
            self.command(v, 'OPEN4,4:PRINT#4,"PAPER":CLOSE4')
            self.assertIn("Auto-opening printer", v.log)


class Numbers(Scans):
    """A number that VICE uses is not Meatloaf's, and all others are."""

    def test_number_changes_sides(self):
        # VICE takes the disk out when the type changes: SYS52992 puts it in.
        script = """trace exec cf00
command 1 "attach \\"%s\\" 9"
""" % self.media["d81"]
        with self.start(*NO_DRIVE, devices="9,30",
                        monitor_script=script) as v:
            self.after_access(v)
            v.set_mem(0xCF00, b"\x60")
            self.assert_load_works(v, 9)
            for _ in range(2):
                v.set_resource("Drive9Type", 1581)
                self.command(v, "SYS52992")
                v.run(3_000_000)        # it starts
                self.assert_vice_load(v, 9)
                text = v.console("iec scan")
                self.assertEqual("1581", parse_scan(text)[9].type, text)
                self.assertNotIn(CONFLICT, text)
                v.set_resource("Drive9Type", 0)
                self.assert_load_works(v, 9)
                self.assertIn(NOTHING, v.console("iec scan"))

    def test_change_during_a_transfer(self):
        """The C64 gets the whole file from Meatloaf; the next access is for
        VICE's drive."""
        with self.start(*NO_DRIVE, devices="9,30") as v:
            self.after_access(v)
            v.set_mem(0xC000, bytes(1024))
            self.command(v, 'LOAD"TEST",9,1', "LOADING")
            half = contents(9)[500:512]
            self.assertTrue(v.run_until(
                lambda: v.mem(0xC000 + 500, 12) == half, 5_000_000, 1000))
            v.set_resource("Drive9Type", 1581)
            self.assertNotIn("ERROR", v.run_until_screen("READY.", READY))
            self.assertEqual(contents(9), v.mem(0xC000, 1024))
            v.run(3_000_000)
            text = v.console("iec scan")
            self.assertEqual("1581", parse_scan(text)[9].type, text)
            self.assertNotIn(CONFLICT, text)

    def test_taken_from_the_start(self):
        with self.start_1541(devices="8,9") as v:
            self.after_access(v)
            text = v.console("iec scan")
            self.assertEqual([8], list(parse_scan(text)), text)
            self.assertNotIn(CONFLICT, text)
            self.assert_vice_load(v, 8)
            self.assert_load_works(v, 9)

    def test_load_from_an_iec_device(self):
        """It goes one step each time it is run. Run more often than the C64
        looks at the lines, it lets a bit go by unseen."""
        with self.start_1541(*self.iec_device(11), devices="9,30") as v:
            v.run_until_screen("READY.", READY)
            self.assert_vice_load(v, 11)
            self.assert_load_works(v, 9)
            self.assertEqual([8, 11], sorted(parse_scan(v.console("iec scan"))))
            self.assert_vice_load(v, 11)
            self.assert_vice_load(v, 8)

    def test_default_vice_uses_only_8(self):
        with self.start(devices="4-30") as v:
            v.run_until_screen("READY.", READY)
            self.assertIn("?FILE NOT FOUND", self.command(
                v, 'LOAD"TEST",8,1', cycles=60_000_000))
            for number in range(4, 31):
                if number != 8:
                    self.assert_load_works(v, number)
            text = v.console("iec scan")
            self.assertEqual([8], list(parse_scan(text)), text)

    def test_virtual_device_on_another_number(self):
        with self.start(*NO_DRIVE, "+drive10truedrive", "-trapdevice10",
                        "-10", self.media["d64"], devices="9,10") as v:
            v.run_until_screen("READY.", READY)
            for _ in range(2):
                self.assert_load_works(v, 9)
                self.assert_vice_load(v, 10)

    def test_printer(self):
        """VICE's printers change sides, too."""
        with self.start(*NO_DRIVE, devices="4,30") as v:
            v.run_until_screen("READY.", READY)
            self.assertEqual([4, 30], self.found(v))
            v.set_resource("Printer4", 1)
            self.assertEqual([30], self.found(v))
            v.set_resource("Printer4", 0)
            self.assertEqual([4, 30], self.found(v))


if __name__ == "__main__":
    unittest.main()
