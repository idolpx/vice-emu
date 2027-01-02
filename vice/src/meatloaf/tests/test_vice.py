"""The harness itself: what the other tests rely on in vice.py."""

import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vice import Vice, ViceError  # noqa: E402

READY = 5_000_000
JIFFY = 16_422         # cycles between two timer interrupts, PAL


class Harness(unittest.TestCase):
    def assert_runs(self, v, cycles):
        """run() really moves the machine this far. The Kernal's clock, one
        step for every timer interrupt, is the witness beside cycles()."""
        before, start = jiffies(v), v.cycles()
        done = v.run(cycles)
        self.assertEqual(done, v.cycles() - start)
        self.assertGreaterEqual(done, cycles)
        self.assertLess(done, cycles + 1000)
        self.assertAlmostEqual((jiffies(v) - before) * JIFFY, cycles,
                               delta=2 * JIFFY)

    def test_snapshot_back_and_forward(self):
        with tempfile.TemporaryDirectory() as folder, Vice() as v:
            early = os.path.join(folder, "early.vsf")
            late = os.path.join(folder, "late.vsf")
            v.run_until_screen("READY.", READY)
            v.set_mem(0xC000, b"early")
            early_cycles = v.cycles()
            v.save_snapshot(early)
            v.run(3_000_000)
            v.set_mem(0xC000, b"later")
            late_cycles = v.cycles()
            v.save_snapshot(late)
            v.run(1_000_000)

            v.load_snapshot(early)
            self.assertEqual(v.mem(0xC000, 5), b"early")
            self.assertAlmostEqual(v.cycles(), early_cycles, delta=100)
            self.assert_runs(v, 1_000_000)

            v.load_snapshot(late)
            self.assertEqual(v.mem(0xC000, 5), b"later")
            self.assertAlmostEqual(v.cycles(), late_cycles, delta=100)
            self.assert_runs(v, 1_000_000)

            v.reset()
            v.load_snapshot(late)
            self.assertAlmostEqual(v.cycles(), late_cycles, delta=100)
            self.assert_runs(v, 1_000_000)

    def test_reset(self):
        for power in (False, True):
            with self.subTest(power=power), Vice() as v:
                v.run_until_screen("READY.", READY)
                v.reset(power)
                self.assertLess(v.cycles(), 100)
                self.assertNotIn("READY.", v.screen())
                v.run_until_screen("READY.", READY)
                self.assertGreater(v.cycles(), 1_000_000)

    def test_resources(self):
        with Vice() as v:
            v.set_resource("Drive9Type", 1581)
            self.assertEqual(v.get_resource("Drive9Type"), 1581)
            v.set_resource("FSDevice10Dir", "/tmp")
            self.assertEqual(v.get_resource("FSDevice10Dir").rstrip("/"), "/tmp")
            with self.assertRaises(ViceError):
                v.set_resource("NoSuchSetting", 1)
            self.assertIn("READY.", v.run_until_screen("READY.", READY))

    def test_trace_is_complete(self):
        with Vice() as v:
            v.run_until_screen("READY.", READY)
            v.set_mem(0xC000, b"\x8D\x00\xD0" * 3 + b"\x60")  # STA $D000
            v.trace(0xD000, operations=2)
            v.type("SYS49152\n")
            v.run(3_000_000)
            self.assertEqual(v.monitor_log.count("(Trace store d000)"), 3)
            # Nothing is left in a buffer: every step shows at once.
            for _ in range(3):
                before = len(v.monitor_log)
                v.step()
                self.assertGreater(len(v.monitor_log), before)

    def test_x64(self):
        with Vice(exe="x64") as v:
            self.assertIn("READY.", v.run_until_screen("READY.", READY))


def jiffies(v):
    return int.from_bytes(v.mem(0xA0, 3), "big")


if __name__ == "__main__":
    unittest.main()
