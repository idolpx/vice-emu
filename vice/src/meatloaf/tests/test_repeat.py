"""The same run twice gives the same bus, line change for line change.

If this fails, time on the PC or an address in its memory has got into the
emulation. The console is off, as a connection comes at a moment of its own.
"""

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_devices import NUMBERS, READY, Library  # noqa: E402
from test_off import CONTENTS  # noqa: E402


class Repeat(Library):
    def record(self, name):
        """Every line change of a LOAD from the 1541, one from Meatloaf and
        the search for devices, and the cycle the computer then is at."""
        path = os.path.join(self.folder, name)
        with self.with_1541("-meatloaflinelog", path) as v:
            v.run_until_screen("READY.", READY)
            self.command(v, 'LOAD"FILE",8,1', cycles=60_000_000)
            self.assertEqual(CONTENTS, v.mem(0x2000, len(CONTENTS)))
            self.assert_load_works(v, 9)
            self.assertEqual(sorted(NUMBERS + [8]), self.found(v))
            cycles = v.cycles()
            v.set_resource("Meatloaf", 0)       # closes the log
        with open(path) as f:
            return f.read().splitlines(), cycles

    def test_same_lines_twice(self):
        first, first_end = self.record("first.log")
        second, second_end = self.record("second.log")
        for i, (a, b) in enumerate(zip(first, second)):
            if a != b:
                self.fail("line %d of the log: %r, then %r" % (i + 1, a, b))
        self.assertEqual(len(first), len(second))
        self.assertEqual(first_end, second_end)
        # The bytes on the bus alone make more changes than this.
        self.assertGreater(len(first), 2 * 8 * len(CONTENTS))


if __name__ == "__main__":
    unittest.main()
