"""Meatloaf's place on the serial bus. fakelib.c plays Meatloaf from a script."""

import contextlib
import glob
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
from vice import DATA, HERE, RESET, Vice, build_fake  # noqa: E402

READY = 5_000_000
# When the C64 has long been at READY. The Kernal then holds CLK low.
IDLE = 3_000_000
# lda $DD00: sta $C000: jmp, and how to start it
WATCH = bytes.fromhex("ad00dd 8d00c0 4c10c0")


def logged(log, what):
    """(cycle, text) of each "read", "say" or "told" line of the library."""
    return [(int(cycle), text) for cycle, text in
            re.findall(r"fake: (\d+) %s (.*)$" % what, log, re.M)]


def reads(log):
    return [lines for _, lines in logged(log, "read")]


def restarts(log):
    return len(re.findall(r"fake: restart$", log, re.M))


def resets(log):
    return len(re.findall(r"Main CPU: RESET", log))


class Bus(unittest.TestCase):
    DISK = ("-drive8type", "1541", "-8")

    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        cls.folder = temporary.name
        cls.fake = build_fake(cls.folder)
        cls.media = make_media(cls.folder)

    def vice(self, script, *args, exe="x64sc"):
        """VICE with the library on, which plays the script (lines)."""
        path = os.path.join(self.folder, "script")
        with open(path, "w") as f:
            f.write("\n".join(script) + "\n")
        variable = mock.patch.dict(os.environ, ML_FAKE_SCRIPT=path)
        variable.start()
        self.addCleanup(variable.stop)
        return Vice(["-meatloaflib", self.fake, "-meatloaf", *args], exe)

    def assert_load_works(self, v, device=8):
        """The C64 loads a 20-block file with the Kernal."""
        v.run_until_screen("READY.", READY)
        v.set_mem(0x2000, bytes(len(CONTENTS)))
        v.set_mem(0x0400, b" " * 1000)
        v.type('LOAD"FILE",%d,1\n' % device)
        v.run_until_screen("LOADING", 10_000_000)
        v.run_until_screen("READY.", 40_000_000)
        self.assertEqual(CONTENTS, v.mem(0x2000, len(CONTENTS)))

    def build(self, name):
        source = shutil.copy(os.path.join(HERE, "c64", name + ".s"),
                             self.folder)
        path = os.path.join(self.folder, name + ".prg")
        subprocess.run(["cl65", "-t", "c64", "-C", "c64-asm.cfg",
                        "-u", "__EXEHDR__", "-o", path, source], check=True)
        return path


class Drives(Bus):
    """What a pull of ATN does to VICE's devices."""

    LISTEN = ["%d read" % (IDLE - 10), "%d pull ATN CLK" % IDLE,
              "%d read" % (IDLE + 1000), "%d pull -" % (IDLE + 1001),
              "%d read" % (IDLE + 11_000)]

    def assert_answers(self, *args, exe="x64sc"):
        with self.vice(self.LISTEN, *args, exe=exe) as v:
            v.run(IDLE + 20_000 - v.cycles())
            self.assertEqual(["CLK", "ATN CLK DATA", "CLK"], reads(v.log))

    def test_fake_listen_reaches_1541(self):
        for exe in ("x64sc", "x64"):
            with self.subTest(exe=exe):
                self.assert_answers("-drive8type", "1541", exe=exe)

    def test_nobody_answers_without_a_drive(self):
        with self.vice(self.LISTEN, "+drive8truedrive",
                       "-drive8type", "0") as v:
            v.run(IDLE + 20_000 - v.cycles())
            self.assertEqual(["CLK", "ATN CLK", "CLK"], reads(v.log))

    def test_each_drive_type_answers_atn(self):
        for drive, rom in (("1571", "dos1571-*"), ("1581", "dos1581-*"),
                           ("2000", "dos2000-*"), ("4000", "dos4000-*"),
                           ("CMDHD", "bootromCMDHD-*")):
            with self.subTest(drive=drive):
                if not glob.glob(os.path.join(DATA, "DRIVES", rom)):
                    self.skipTest("VICE has no ROM for the %s" % drive)
                number = {"CMDHD": "4844"}.get(drive, drive)
                self.assert_answers("-drive8type", number)

    def test_iec_device_answers_atn(self):
        self.assert_answers("+drive8truedrive", "+drive10truedrive",
                            "-busdevice10", "-devicebackend10", "1",
                            "-fs10", self.media["folder"])

    def test_four_drives_in_step(self):
        script = ["%d pull ATN CLK" % IDLE]
        script += ["%d read" % (IDLE + 50 * i) for i in range(1, 201)]
        args = []
        for unit in (8, 9, 10, 11):
            args += ["-drive%dtype" % unit, "1541",
                     "-drive%dtruedrive" % unit]
        with self.vice(script, *args) as v:
            v.run(IDLE + 20_000 - v.cycles())
            self.assertEqual(["ATN CLK DATA"] * 200, reads(v.log))
            self.assertNotIn("re-entered", v.log)

    def test_drives_are_not_ahead(self):
        """A drive that had been run past the cycle Meatloaf is at would see
        its pulls late. So the time a 1541 takes to answer a released CLK with
        a released DATA must not depend on what else runs the drive."""
        script = []
        for start in range(IDLE, IDLE + 10 * 20_011, 20_011):
            script += ["%d pull ATN CLK" % start,
                       "%d pull ATN" % (start + 1000)]
            script += ["%d read" % (start + 1000 + i) for i in range(1, 400)]
            script += ["%d pull -" % (start + 1400)]
        # Without the C64's pull of CLK: LDA #$07: STA $DD00, then watch.
        program = bytes.fromhex("a907 8d00dd 4c10c0")
        times = {}
        for name, idle, loop in (
                ("quiet", 3, bytes.fromhex("4c10c0")),
                ("busy", 3, WATCH), ("no idle", 0, WATCH)):
            with self.vice(script, "-drive8type", "1541",
                           "-drive8idle", str(idle)) as v:
                v.run_until_screen("READY.", IDLE)
                v.set_mem(0xC000, program.ljust(16, b"\0") + loop)
                v.type("SYS49152\n")
                v.run(IDLE + 250_000 - v.cycles())
                answers, last = [], None
                for cycle, lines in logged(v.log, "read"):
                    after = (cycle - IDLE) % 20_011 - 1000
                    if after == 1:
                        answers.append(None)
                    if answers[-1] is None and "DATA" not in lines:
                        answers[-1] = after
                self.assertEqual(10, len(answers), name)
                self.assertNotIn(None, answers, name)
                times[name] = answers
        every = sum(times.values(), [])
        self.assertGreater(min(every), 1, times)
        self.assertLess(max(every) - min(every), 40, times)

    def test_idle_drive_modes(self):
        for name, mode in (("no idle", 0), ("trap idle", 2)):
            with self.subTest(mode=name), self.vice(
                    self.LISTEN, "-drive8type", "1541",
                    "-drive8idle", str(mode), "-8", self.media["d64"]) as v:
                v.run(IDLE + 20_000 - v.cycles())
                self.assertEqual(["CLK", "ATN CLK DATA", "CLK"], reads(v.log))
                self.assert_load_works(v)

    def test_idle_drive_skips_cycles(self):
        """With a drive in this mode VICE's monitor cannot run a number of
        instructions: it does not stop, with or without Meatloaf. So the
        machine runs freely here."""
        with self.vice(self.LISTEN, "-drive8type", "1541", "-drive8idle", "1",
                       "-8", self.media["d64"]) as v:
            v.run_freely(lambda: len(reads(v.log)) == 3)
            self.assertEqual(["CLK", "ATN CLK DATA", "CLK"], reads(v.log))
            v.set_mem(0x0400, b" " * 1000)
            v.type('LOAD"FILE",8,1\n')
            v.run_freely(lambda: "READY." in v.screen())
            self.assertEqual(CONTENTS, v.mem(0x2000, len(CONTENTS)))


class Computer(Bus):
    """What the C64 sees of Meatloaf, and Meatloaf of the C64."""

    def test_fake_data_reaches_c64(self):
        for args in (["-drive8type", "1541"],
                     ["+drive8truedrive", "-drive8type", "0"]):
            with self.subTest(args=args), self.vice(
                    ["%d pull DATA" % IDLE, "%d pull -" % (IDLE + 100_000)],
                    *args) as v:
                v.run_until_screen("READY.", IDLE)
                v.set_mem(0xC010, WATCH)
                v.type("SYS49168\n")
                seen = []
                for cycle in (-50_000, 50_000, 150_000):
                    v.run(IDLE + cycle - v.cycles())
                    seen.append(v.mem(0xC000, 1)[0] >> 7)
                self.assertEqual([1, 0, 1], seen)

    def test_atn_of_the_computer_is_told(self):
        with self.vice([], "-drive8type", "1541", "-8",
                       self.media["d64"]) as v:
            self.assert_load_works(v)
            told = [lines for _, lines in logged(v.log, "told")
                    if "RESET" not in lines][1:]
            # LISTEN, TALK, and the two after them, each low and then high.
            self.assertGreater(len(told), 5)
            self.assertEqual(
                [n % 2 == 0 for n in range(len(told))],
                ["ATN" in lines for lines in told])

    def test_removed_drive_lets_go(self):
        """Nobody writes to the bus after the drive is gone."""
        script = ["%d pull ATN" % IDLE, "%d read" % (IDLE + 5000),
                  "%d pull -" % (IDLE + 6000), "%d read" % (IDLE + 6001),
                  "%d read" % (IDLE + 9000)]
        for name, value in (("Drive8Type", 0), ("Drive8TrueEmulation", 0)):
            with self.subTest(name=name), self.vice(
                    script, "-drive8type", "1541") as v:
                v.run(IDLE + 1000 - v.cycles())
                v.set_resource(name, value)
                v.run(20_000)
                self.assertEqual("ATN CLK", reads(v.log)[0])

    def test_replaced_drive_lets_go(self):
        """The same when a device without a processor gets the number, which
        pulls nothing before the next ATN."""
        script = ["%d pull ATN" % IDLE, "%d pull -" % (IDLE + 950),
                  "%d read" % (IDLE + 951), "%d read" % (IDLE + 958)]
        with self.vice(script, "-drive8type", "1541") as v:
            v.run(IDLE + 955 - v.cycles())
            v.set_resource("BusDevice8", 1)
            v.run(20_000)
            self.assertEqual(["CLK DATA", "CLK"], reads(v.log))

    def test_computer_reads_back_what_it_wrote(self):
        """$DD00 gives the computer its own outputs besides CLK and DATA. ATN is
        in the same bits of VICE's bus and stays there when no drive is on."""
        # LDA #$07, STA $DD00, LDA $DD00, STA $C000, RTS
        program = bytes.fromhex("a9078d00ddad00dd8d00c060")
        for types in ((0,), (1541, 0), (1581, 0), (1541, 1581)):
            with self.subTest(types=types), self.vice(
                    [], "-drive8type", str(types[0])) as v:
                v.run_until_screen("READY.", IDLE)
                for drive_type in types[1:]:
                    v.set_resource("Drive8Type", drive_type)
                v.set_mem(0xC100, program)
                v.type("SYS49408\n")
                v.run(1_000_000)
                self.assertEqual("c7", v.mem(0xC000, 1).hex())

    def test_srq_edges_keep_their_cycle(self):
        script = []
        for start in range(4_000_000, 4_001_800, 200):
            script += ["%d pull SRQ" % start, "%d pull -" % (start + 20)]
        program = self.build("srqcount")
        for exe in ("x64sc", "x64"):
            with self.subTest(exe=exe), self.vice(script, exe=exe) as v:
                v.run_until_screen("READY.", IDLE)
                v.load_prg(program)
                v.run(3_900_000 - v.cycles())
                self.assertEqual(b"\0\1", v.mem(0xC000, 2))
                v.run(200_000)
                self.assertEqual(9, v.mem(0xC000, 1)[0])
                data = v.mem(0xC100, 18)
                times = [data[i] | data[i + 1] << 8 for i in range(0, 18, 2)]
                gaps = [(a - b) & 0xFFFF for a, b in zip(times, times[1:])]
                for gap in gaps:
                    self.assertAlmostEqual(200, gap, delta=8, msg=gaps)

    def test_line_log(self):
        path = os.path.join(self.folder, "lines.log")
        with self.vice(["%d pull DATA SRQ" % IDLE,
                        "%d pull -" % (IDLE + 500)],
                       "-meatloaflinelog", path,
                       "+drive8truedrive", "-drive8type", "0") as v:
            v.run(IDLE + 20_000 - v.cycles())
            with open(path) as f:       # complete while VICE still runs
                lines = f.read().splitlines()
            v.reset()
            v.run(50_000)
        for line in lines:
            self.assertRegex(line, r"^\d+ A[01] C[01] D[01] S[01] R[01] "
                                   r"m[0-9a-f]{2}$")
        self.assertEqual(["%d A1 C0 D0 S0 R1 m0c" % IDLE,
                          "%d A1 C0 D1 S1 R1 m00" % (IDLE + 500)], lines[-2:])
        with open(path) as f:
            lines = f.read().splitlines()
        cycles = [int(line.split()[0]) for line in lines]
        self.assertEqual(sorted(cycles), cycles)
        states = [line.split(" ", 1)[1] for line in lines]
        for before, after in zip(states, states[1:]):
            self.assertNotEqual(before, after)
        # VICE's reset holds RESET for 20 000 cycles.
        low = [c for c, s in zip(cycles, states) if "R0" in s][-1]
        high = [c for c, s in zip(cycles, states) if "R1" in s and c > low][0]
        self.assertGreater(low, IDLE + 500)
        self.assertLessEqual(high - low, 20_000)

    def test_numbers_in_use(self):
        """What VICE itself uses is given to the library when it starts."""
        none = ["+drive8truedrive", "-drive8type", "0"]
        for args, mask in (
                ([], 0x100), (none, 0),
                (["-drive9type", "1581"], 0x300),
                # True Drive without a drive does not count.
                (none + ["-drive9truedrive"], 0),
                (none + ["-trapdevice9", "+trapdevice10"], 0x200),
                (none + ["-busdevice11"], 0x800),
                (none + ["-devicebackend4", "1"], 0x10)):
            with self.subTest(args=args), self.vice([], *args) as v:
                self.assertEqual(["0x%X" % mask], re.findall(
                    r"fake: devices_taken = (\S+)", v.log))

    def test_numbers_change(self):
        """The library is told at once, whatever setting did it."""
        def told(v):
            return [int(t, 16) for t in re.findall(
                r"fake: devices_taken = (\S+)", v.log)]

        with self.vice([], "+drive8truedrive", "-drive8type", "0") as v:
            v.run_until_screen("READY.", IDLE)
            self.assertEqual([0], told(v))
            for name, value, mask in (
                    ("Drive9Type", 1581, 0x200), ("Drive9Type", 1541, None),
                    ("Printer4", 1, 0x210), ("Drive9Type", 0, 0x10),
                    ("BusDevice11", 1, 0x810), ("Printer4", 0, 0x800),
                    ("TrapDevice10", 1, 0xC00), ("BusDevice11", 0, 0x400),
                    ("TrapDevice10", 0, 0)):
                with self.subTest(name=name, value=value):
                    before = told(v)
                    v.set_resource(name, value)
                    v.run(1100)
                    self.assertEqual([mask] if mask is not None else [],
                                     told(v)[len(before):])

    def test_iec_device_is_run_while_nobody_looks(self):
        """It sees all that Meatloaf did since the last look at the lines."""
        script = ["%d pull ATN" % IDLE, "%d pull ATN CLK" % (IDLE + 10),
                  "%d read" % (IDLE + 11),
                  "%d pull ATN" % (IDLE + 1000), "%d read" % (IDLE + 1100)]
        with self.vice(script, "+drive8truedrive", "-drive8type", "0",
                       "-busdevice11") as v:
            v.run_until_screen("READY.", IDLE)
            v.type("POKE56576,7\n")        # the computer lets CLK go
            v.run(IDLE + 2000 - v.cycles())
            # Ready for the first bit: it saw CLK low, and high again.
            self.assertEqual(["ATN CLK DATA", "ATN"], reads(v.log))


class Interrupted(Bus):
    """Resets, snapshots and switching off in the middle of something."""

    def test_reset_by_meatloaf(self):
        script = ["%d pull RESET CLK" % IDLE, "%d read" % (IDLE + 10_000),
                  "%d pull -" % (IDLE + 20_000),
                  "%d pull RESET" % (IDLE + 4_000_000),
                  "%d pull -" % (IDLE + 4_020_000)]
        with self.vice(script, *self.DISK, self.media["d64"]) as v:
            v.run_until_screen("READY.", IDLE)
            before = resets(v.log), restarts(v.log), logged(v.log, "told")
            v.run(IDLE - 1000 - v.cycles())
            v.set_mem(0x0400, b" " * 1000)
            v.run(100_000)
            self.assertEqual(before[0] + 1, resets(v.log))
            self.assertLess(v.cycles(), 200_000)
            (cycle, lines), = logged(v.log, "read")
            self.assertEqual(IDLE + 10_000, cycle)
            self.assertIn("RESET", lines)
            v.run_until_screen("READY.", IDLE)
            self.assertEqual(before[1], restarts(v.log))
            self.assertFalse([t for _, t in logged(v.log, "told")
                              [len(before[2]):] if "RESET" in t])
            v.run(3_900_000 - v.cycles())
            self.assertEqual(before[0] + 1, resets(v.log))
            v.set_mem(0x0400, b" " * 1000)
            v.run(200_000)
            self.assertEqual(before[0] + 2, resets(v.log))
            self.assert_load_works(v)

    def test_reset_by_meatloaf_also_resets_the_drive(self):
        """Whatever IECReset says of the computer's own resets."""
        with self.vice(["%d pull RESET" % IDLE, "%d pull -" % (IDLE + 500)],
                       "-drive8type", "1541", "-iecreset", "0") as v:
            def drive_resets():
                return len(re.findall(r"Unit 8: RESET", v.log))
            # VICE resets the drives with the computer's first reset after
            # the start, whatever the setting.
            v.run(1000)
            v.reset()
            v.run(30_000)
            before = drive_resets()
            self.assertGreater(before, 0)
            v.reset()
            v.run(30_000)
            self.assertEqual(before, drive_resets())
            v.run(IDLE)
            self.assertEqual(before + 1, drive_resets())

    def test_reset_is_told(self):
        """A reset of the C64 starts Meatloaf again and holds RESET a while."""
        with self.vice([]) as v:
            v.run_until_screen("READY.", READY)
            restarted, told = restarts(v.log), len(logged(v.log, "told"))
            v.reset()
            v.run(100_000)
            self.assertEqual(restarted + 1, restarts(v.log))
            pulse = [(c, t) for c, t in logged(v.log, "told")[told:]]
            self.assertIn("RESET", pulse[0][1])
            end = next(c for c, t in pulse if "RESET" not in t)
            self.assertEqual(20_000, end - pulse[0][0])

    def test_reset_during_pull(self):
        for lines in ("CLK", "ATN CLK DATA"):
            with self.subTest(lines=lines), self.vice(
                    ["%d pull %s" % (IDLE, lines),
                     "%d read" % (IDLE + 100_500)],
                    *self.DISK, self.media["d64"]) as v:
                v.run(IDLE + 100_000 - v.cycles())
                v.reset()
                v.run(1000)
                self.assertEqual(1, len(reads(v.log)))
                self.assertNotIn("ATN", reads(v.log)[0])
                self.assert_load_works(v)

    def test_off_during_pull(self):
        for lines in ("CLK", "ATN CLK DATA"):
            for args in ((*self.DISK, self.media["d64"]),
                         ("+drive8truedrive", "-trapdevice8", "-8",
                          self.media["d64"])):
                with self.subTest(lines=lines, args=args), self.vice(
                        ["%d pull %s" % (IDLE, lines)], *args) as v:
                    v.run(IDLE + 1000 - v.cycles())
                    v.set_resource("Meatloaf", 0)
                    v.run(100_000)
                    self.assertEqual(0x80, v.mem(0xDD00, 1, "io")[0] & 0xC0)
                    self.assert_load_works(v)

    def test_on_and_off_during_a_load(self):
        """The bus goes on as it was."""
        with self.vice([], *self.DISK, self.media["d64"]) as v:
            v.run_until_screen("READY.", READY)
            v.set_mem(0x0400, b" " * 1000)
            v.type('LOAD"FILE",8,1\n')
            v.run_until_screen("LOADING", 10_000_000)
            for value in (0, 1, 0, 1):
                v.run(300_000)
                v.set_resource("Meatloaf", value)
            v.run_until_screen("READY.", 40_000_000)
            self.assertEqual(CONTENTS, v.mem(0x2000, len(CONTENTS)))

    def test_clock_goes_forward(self):
        with self.vice(["1000000 say first", "5000000 say second"],
                       *self.DISK, self.media["d64"]) as v:
            v.run(3_000_000)
            self.assertEqual(["first"],
                             [text for _, text in logged(v.log, "say")])
            v.reset()
            v.run(1_900_000)
            self.assertEqual(1, len(logged(v.log, "say")))
            v.run(200_000)
            self.assertEqual(["first", "second"],
                             [text for _, text in logged(v.log, "say")])
            self.assert_load_works(v)

    def test_snapshot(self):
        path = os.path.join(self.folder, "snapshot")
        for lines in ("DATA", "ATN CLK"):
            with self.subTest(lines=lines), self.vice(
                    ["%d pull %s" % (IDLE, lines), "%d read" % (IDLE + 900),
                     "%d read" % (IDLE + 20_000), "4500000 say late"],
                    *self.DISK, self.media["d64"]) as v:
                v.run(2_000_000)
                v.save_snapshot(path)
                v.run(IDLE + 1000 - v.cycles())
                self.assertEqual(1, len(reads(v.log)))
                restarted = restarts(v.log)
                v.load_snapshot(path)
                self.assertLess(v.cycles(), 2_100_000)
                v.run(21_000)
                self.assertEqual(restarted + 1, restarts(v.log))
                self.assertEqual(["CLK"], reads(v.log)[1:])
                v.run(1_600_000)
                self.assertEqual(1, len(logged(v.log, "say")))
                self.assert_load_works(v)

    def test_other_clock_rate(self):
        """PAL to NTSC: the library restarts with the new rate. It is not
        started anew, which would bring settings changed meanwhile."""
        with self.vice([], *self.DISK, self.media["d64"]) as v:
            v.run_until_screen("READY.", READY)
            v.set_resource("MachineVideoStandard", 2)
            self.assertEqual(
                ["985248", "1022730"],
                re.findall(r"fake: clock_hz = (\d+)", v.log))
            self.assertEqual(1, v.log.count("fake: start\n"))
            self.assertNotIn("fake: stop\n", v.log)
            self.assertIn("Meatloaf: started again: the computer now runs at "
                          "1022730 cycles a second", v.log)
            self.assertEqual(1, v.get_resource("Meatloaf"))
            v.run(100_000)
            self.assert_load_works(v)


class StoppedInDrive(Bus):
    """The monitor stops in the middle of a drive's run, where anything can be
    changed. Here Meatloaf reads the lines all the time, so that it is its own
    read_lines() that runs the drive: its code must not go away under it."""

    POLL = (["%d pull CLK" % IDLE]
            + ["%d read" % cycle for cycle in range(IDLE, IDLE + 63_000, 7)]
            + ["%d pull -" % (IDLE + 63_001)])

    @contextlib.contextmanager
    def stopped(self, script=POLL, *args):
        with self.vice(script, "-drive8type", "1541", "-8", self.media["d64"],
                       *args) as v:
            v.run(IDLE + 1000 - v.cycles())
            v.stop_in_drive()
            self.assertNotIn("stop", self.events(v))
            yield v
            self.assertNotIn("while it runs", v.log)
            self.assertNotIn("re-entered", v.log)

    def events(self, v):
        return re.findall(r"fake: (start|stop|restart)$", v.log, re.M)[1:]

    def go_on(self, v, cycles=100_000):
        v.resume()
        v.stop()
        v.run(cycles)

    def assert_load_works_after_reset(self, v):
        """VICE's monitor runs the drive it stopped once more with every
        command. That leaves the drive ahead of the computer, and LOAD fails
        until the next reset, without Meatloaf too."""
        v.reset(power=True)
        v.run(READY)
        self.assert_load_works(v)

    def test_off(self):
        with self.stopped() as v:
            v.set_resource("Meatloaf", 0)
            self.assertEqual(0, v.get_resource("Meatloaf"))
            self.assertEqual(0x80, v.mem(0xDD00, 1, "io")[0] & 0xC0)
            count = len(reads(v.log))
            self.go_on(v)
            self.assertEqual("stop", self.events(v)[-1])
            self.assertLessEqual(len(reads(v.log)), count + 1)
            self.assertIn("Meatloaf: off", v.log)
            self.assert_load_works_after_reset(v)

    def test_off_and_on(self):
        with self.stopped() as v:
            for value in (0, 1, 0, 1):
                v.set_resource("Meatloaf", value)
                self.assertEqual(value, v.get_resource("Meatloaf"))
            self.go_on(v)
            self.assertEqual(["stop", "start"], self.events(v)[-2:])
            self.assertEqual(1, self.events(v).count("stop"))
            self.assert_load_works_after_reset(v)

    def watch_bus(self, v):
        """The computer reads the lines all the time, which runs the drive."""
        v.run_until_screen("READY.", READY)
        v.set_mem(0xC000, WATCH)
        v.type("SYS49152\n")
        v.run(200_000)

    def test_on_and_off(self):
        """Meatloaf is off when the drive stops."""
        with self.vice([], *self.DISK, self.media["d64"]) as v:
            self.watch_bus(v)
            v.set_resource("Meatloaf", 0)
            v.stop_in_drive()
            starts = v.log.count("fake: start\n")
            for value, more in ((1, 1), (0, 1), (1, 2)):
                v.set_resource("Meatloaf", value)
                self.assertEqual(value, v.get_resource("Meatloaf"))
                self.go_on(v)
                self.assertEqual(starts + more, v.log.count("fake: start\n"))
                v.stop_in_drive()
            v.set_resource("Meatloaf", 0)
            v.set_resource("Meatloaf", 1)
            v.set_resource("Meatloaf", 0)
            self.go_on(v)
            self.assertEqual(starts + 2, v.log.count("fake: start\n"))
            self.assertEqual(starts + 2, v.log.count("fake: stop\n"))

    def test_failed_switch_on(self):
        """It can only be said in the log."""
        with self.stopped() as v:
            v.set_resource("Meatloaf", 0)
            v.set_resource("MeatloafLibrary", "/nowhere/libmeatloaf.so")
            v.set_resource("Meatloaf", 1)
            self.go_on(v)
            self.assertEqual(0, v.get_resource("Meatloaf"))
            self.assertIn("cannot load /nowhere/libmeatloaf.so", v.log)
            self.assert_load_works_after_reset(v)

    def test_clock_rate(self):
        with self.stopped() as v:
            v.set_resource("MachineVideoStandard", 2)
            self.go_on(v)
            self.assertEqual(["985248", "1022730"],
                             re.findall(r"fake: clock_hz = (\d+)", v.log))
            self.assertEqual(1, v.get_resource("Meatloaf"))
            self.assertNotIn("stop", self.events(v))
            self.assertNotIn("start", self.events(v))
            self.assert_load_works_after_reset(v)

    def test_clock_rate_and_off(self):
        with self.stopped() as v:
            v.set_resource("MachineVideoStandard", 2)
            v.set_resource("Meatloaf", 0)
            self.go_on(v)
            self.assertEqual("stop", self.events(v)[-1])
            self.assertEqual(1, v.log.count("fake: start\n"))
            self.assert_load_works_after_reset(v)

    def test_snapshot(self):
        path = os.path.join(self.folder, "in-drive")
        with self.vice(self.POLL, *self.DISK, self.media["d64"]) as v:
            v.run(2_500_000)
            v.save_snapshot(path)
            v.run(IDLE + 1000 - v.cycles())
            v.stop_in_drive()
            count = restarts(v.log)
            v.undump(path)
            self.go_on(v)
            self.assertNotIn("while it runs", v.log)
            self.assertEqual(count + 1, restarts(v.log))
            self.assert_load_works_after_reset(v)

    def test_reset(self):
        with self.stopped() as v:
            count = restarts(v.log)
            v._ask(RESET, b"\0")
            self.go_on(v)
            self.assertEqual(count + 1, restarts(v.log))
            self.assert_load_works_after_reset(v)

    def test_quit(self):
        for change in (None, ("Meatloaf", 0), ("MachineVideoStandard", 2)):
            with self.subTest(change=change), self.stopped() as v:
                if change:
                    v.set_resource(*change)
                v.quit()

    def test_quit_in_computers_run(self):
        """Here Meatloaf can still be stopped."""
        with self.vice([], *self.DISK, self.media["d64"]) as v:
            self.watch_bus(v)
            v.stop_in_drive()
            v.quit()
            self.assertEqual("stop", self.events(v)[-1])
            self.assertNotIn("while it runs", v.log)


if __name__ == "__main__":
    unittest.main()
