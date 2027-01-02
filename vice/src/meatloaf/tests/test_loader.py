"""Switching Meatloaf on and off in VICE, its settings, and fakelib.c itself."""

import ctypes
import os
import re
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vice import Vice, ViceError, build_fake, program_path  # noqa: E402

READY = 5_000_000
MISSING = "/nowhere/libmeatloaf.so"


def switches(log):
    """Every start and stop of the fake library, in order."""
    return re.findall(r"fake: (start|stop)$", log, re.M)


def settings(log):
    """What the fake library was given at its last start."""
    return dict(re.findall(r"fake: (\w+) = (.*)$", log, re.M))


class WithFake(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        cls.folder = temporary.name
        cls.fake = build_fake(cls.folder)

    def other_fake(self, *defines):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        return build_fake(temporary.name, *defines)


class Loader(WithFake):
    def assert_off(self, v):
        """Meatloaf is off, and VICE goes on as if nothing had happened."""
        self.assertEqual(0, v.get_resource("Meatloaf"))
        v.run_until_screen("READY.", READY)

    def test_missing_library(self):
        with Vice(["-meatloaflib", MISSING, "-meatloaf"]) as v:
            self.assertIn("Meatloaf: cannot load " + MISSING, v.log)
            self.assert_off(v)
            with self.assertRaises(ViceError):
                v.set_resource("Meatloaf", 1)
            self.assertEqual(2, v.log.count("Meatloaf: cannot load"))
            self.assert_off(v)
            v.set_resource("MeatloafLibrary", self.fake)
            v.set_resource("Meatloaf", 1)
            self.assertEqual(1, v.get_resource("Meatloaf"))

    def test_settings_file_with_missing_library(self):
        path = os.path.join(self.folder, "vicerc")
        with open(path, "w") as f:
            f.write('[C64SC]\nMeatloaf=1\nMeatloafLibrary="%s"\n' % MISSING)
        with Vice(["-addconfig", path]) as v:
            self.assertIn("Meatloaf: cannot load " + MISSING, v.log)
            self.assert_off(v)

    def test_settings_file_loaded_while_running(self):
        """VICE saves and loads settings in the order of their registration:
        the library must start after all of its own are there."""
        path = os.path.join(self.folder, "saved")
        script = """ressave "%s"
resset "Meatloaf" "0"
resset "MeatloafTCPPort" "-1"
resset "MeatloafDevices" "4"
resload "%s"
""" % (path, path)
        with Vice(["-meatloaflib", self.fake, "-meatloaf",
                   "-meatloaftcp", "2323", "-meatloafdevices", "9"],
                  monitor_script=script) as v:
            self.assertEqual(["start", "stop", "start"], switches(v.log))
            last_start = v.log.split("fake: stop")[1]
            self.assertEqual("2323", settings(last_start)["tcp_port"])
            self.assertEqual("0x200", settings(last_start)["devices_on"])
            self.assertNotIn("takes effect", v.log)

    def test_relative_path_without_a_working_folder(self):
        folder = tempfile.mkdtemp()
        before = os.getcwd()
        os.chdir(folder)
        try:
            v = Vice()
            v.__enter__()
        finally:
            os.chdir(before)
            os.rmdir(folder)
        self.addCleanup(v.__exit__)
        for name, library in (("MeatloafLibrary", "some.so"),
                              ("MeatloafSDDir", self.fake)):
            v.set_resource("MeatloafLibrary", library)
            v.set_resource(name, "some.so")
            with self.subTest(name=name), self.assertRaises(ViceError):
                v.set_resource("Meatloaf", 1)
        self.assertEqual(2, v.log.count(
            "Meatloaf: cannot find the full path of some.so"))
        self.assertEqual([], switches(v.log))
        self.assert_off(v)

    def test_wrong_version(self):
        fake = self.other_fake("FAKE_VERSION=2")
        with Vice(["-meatloaflib", fake, "-meatloaf"]) as v:
            self.assertIn("Meatloaf: the library has interface version 2, "
                          "this VICE needs 1", v.log)
            self.assertEqual([], switches(v.log))
            self.assert_off(v)

    def test_missing_function(self):
        fake = self.other_fake("FAKE_WITHOUT_RESTART")
        with Vice(["-meatloaflib", fake, "-meatloaf"]) as v:
            self.assertIn("Meatloaf: the library has no function ml_restart",
                          v.log)
            self.assertEqual([], switches(v.log))
            self.assert_off(v)

    def test_library_does_not_start(self):
        with mock.patch.dict(os.environ, ML_FAKE_SCRIPT="/nowhere/script"), \
                Vice(["-meatloaflib", self.fake, "-meatloaf"]) as v:
            self.assertIn("Meatloaf: cannot start: no script /nowhere/script",
                          v.log)
            self.assert_off(v)

    def test_on_off_on(self):
        with Vice(["-meatloaflib", self.fake, "-meatloaf"]) as v:
            self.assertEqual(1, v.get_resource("Meatloaf"))
            self.assertEqual(["start"], switches(v.log))
            v.run_until_screen("READY.", READY)
            v.set_resource("Meatloaf", 1)       # is on already
            self.assertEqual(["start"], switches(v.log))
            v.set_resource("Meatloaf", 0)
            self.assertEqual(0, v.get_resource("Meatloaf"))
            self.assertEqual(["start", "stop"], switches(v.log))
            v.set_resource("Meatloaf", 1)
            self.assertEqual(["start", "stop", "start"], switches(v.log))
            v.run(100_000)

    def test_order_of_options(self):
        for exe in ("x64sc", "x64"):
            with self.subTest(exe=exe), \
                    Vice(["-meatloaf", "-meatloaflib", self.fake], exe) as v:
                self.assertEqual(["start"], switches(v.log))
                self.assertNotIn("cannot", v.log)
        with Vice(["-meatloaf", "-meatloaflib", self.fake, "+meatloaf"]) as v:
            self.assertEqual([], switches(v.log))

    def test_stops_when_vice_ends(self):
        with Vice(["-meatloaflib", self.fake, "-meatloaf"]) as v:
            v.run(1000)
            v.quit()
            self.assertEqual(["start", "stop"], switches(v.log))

    def test_default_library(self):
        def expect_start(log):
            self.assertIn("Meatloaf: cannot load libmeatloaf.so", log[0])
            self.assertEqual(["start"], switches(log[1]))

        # In the data folder, which vice.py's -directory does not change.
        logs = []
        for folder in ("/nowhere", self.folder):
            with mock.patch.dict(os.environ, VICE_DATADIR=folder), \
                    Vice(["-meatloaf"]) as v:
                logs.append(v.log)
        self.assertIn("/nowhere", logs[0])
        expect_start(logs)
        # Next to the program, which wins.
        with tempfile.TemporaryDirectory() as folder:
            program = shutil.copy(program_path("x64sc"), folder)
            logs = []
            for data in ("/nowhere", os.path.dirname(
                    self.other_fake("FAKE_VERSION=2"))):
                with mock.patch.dict(os.environ, VICE_DATADIR=data), \
                        Vice(["-meatloaf"], program) as v:
                    logs.append(v.log)
                shutil.copy(self.fake, folder)
            expect_start(logs)


class Settings(WithFake):
    def test_defaults(self):
        with Vice(["-meatloaflib", self.fake, "-meatloaf"]) as v:
            given = settings(v.log)
            self.assertRegex(given["flash_dir"], r"/vice/meatloaf/flash$")
            self.assertRegex(given["sd_dir"], r"/vice/meatloaf/sd$")
            self.assertTrue(given["sd_dir"].startswith(v._folder))
            self.assertEqual("(none)", given["console_log"])
            self.assertEqual("-1", given["tcp_port"])
            self.assertEqual("0", given["remote_access"])
            self.assertEqual("0x40010310", given["devices_on"])
            self.assertEqual("0x100", given["devices_taken"])
            self.assertEqual("985248", given["clock_hz"])

    def test_given(self):
        with Vice(["-meatloaflib", self.fake, "-meatloaf", "-ntsc",
                   "-meatloafflash", "/a/flash", "-meatloafsd", "sd",
                   "-meatloaftcp", "2323", "-meatloafremote",
                   "-meatloafconsolelog", "/a/log",
                   "-meatloaflinelog", "/a/lines",
                   "-meatloafdevices", "8"]) as v:
            given = settings(v.log)
            self.assertEqual("/a/flash", given["flash_dir"])
            self.assertEqual(os.path.join(os.getcwd(), "sd"), given["sd_dir"])
            self.assertEqual("/a/log", given["console_log"])
            self.assertEqual("2323", given["tcp_port"])
            self.assertEqual("1", given["remote_access"])
            self.assertEqual("0x100", given["devices_on"])
            self.assertEqual("1022730", given["clock_hz"])
            self.assertEqual("/a/lines", v.get_resource("MeatloafLineLog"))

    def test_device_list(self):
        with Vice(["-meatloaflib", self.fake]) as v:
            for text, mask in (("4,9-15,29,30", "0x6000FE10"),
                               ("4-30", "0x7FFFFFF0")):
                v.set_resource("MeatloafDevices", text)
                v.set_resource("Meatloaf", 1)
                self.assertEqual(mask, settings(v.log)["devices_on"])
                v.set_resource("Meatloaf", 0)
            v.set_resource("MeatloafDevices", "4,9")
            for text in ("3-", "31", "x", "3", "9-8", "8,", ",8", "8-", "8 9",
                         "-8", "8-9-10", "4294967304", "8-31"):
                with self.subTest(text=text), self.assertRaises(ViceError):
                    v.set_resource("MeatloafDevices", text)
                self.assertEqual("4,9", v.get_resource("MeatloafDevices"))

    def test_no_devices(self):
        path = os.path.join(self.folder, "no-devices")
        with open(path, "w") as f:      # the monitor cannot set an empty text
            f.write('[C64SC]\nMeatloafDevices=""\n')
        with Vice(["-addconfig", path, "-meatloaflib", self.fake,
                   "-meatloaf"]) as v:
            self.assertEqual("0x0", settings(v.log)["devices_on"])

    def test_port(self):
        with Vice() as v:
            for port in (-1, 0, 65535):
                v.set_resource("MeatloafTCPPort", port)
            for port in (-2, 65536):
                with self.subTest(port=port), self.assertRaises(ViceError):
                    v.set_resource("MeatloafTCPPort", port)
            self.assertEqual(65535, v.get_resource("MeatloafTCPPort"))

    def test_remote_access(self):
        with Vice(["-meatloafremote", "+meatloafremote"]) as v:
            self.assertEqual(0, v.get_resource("MeatloafRemoteAccess"))
            v.set_resource("MeatloafRemoteAccess", 1)
            for value in (-1, 2):
                with self.subTest(value=value), self.assertRaises(ViceError):
                    v.set_resource("MeatloafRemoteAccess", value)
            self.assertEqual(1, v.get_resource("MeatloafRemoteAccess"))

    def test_change_while_on(self):
        """Takes effect when Meatloaf is next switched on."""
        with Vice(["-meatloaflib", self.fake, "-meatloaf"]) as v:
            notice = "takes effect when Meatloaf is switched on again"
            v.set_resource("MeatloafTCPPort", -1)       # no change
            self.assertNotIn(notice, v.log)
            v.set_resource("MeatloafTCPPort", 2323)
            self.assertIn("MeatloafTCPPort " + notice, v.log)
            v.set_resource("MeatloafRemoteAccess", 1)
            self.assertIn("MeatloafRemoteAccess " + notice, v.log)
            v.set_resource("MeatloafLibrary", MISSING)
            self.assertIn("MeatloafLibrary " + notice, v.log)
            self.assertEqual(["start"], switches(v.log))
            self.assertEqual(1, v.get_resource("Meatloaf"))
            v.set_resource("MeatloafLibrary", self.fake)
            v.set_resource("Meatloaf", 0)
            v.set_resource("Meatloaf", 1)
            self.assertEqual("2323", settings(v.log)["tcp_port"])
            self.assertEqual("1", settings(v.log)["remote_access"])


class Host(ctypes.Structure):
    READ = ctypes.CFUNCTYPE(ctypes.c_uint8, ctypes.c_void_p, ctypes.c_uint64)
    PULL = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint64,
                            ctypes.c_uint8)
    LOG = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_char_p)
    _fields_ = [("ctx", ctypes.c_void_p), ("read_lines", READ),
                ("set_pulls", PULL), ("log", LOG)]


class Config(ctypes.Structure):
    _fields_ = [("start_clk", ctypes.c_uint64), ("clock_hz", ctypes.c_double),
                ("flash_dir", ctypes.c_char_p), ("sd_dir", ctypes.c_char_p),
                ("console_log", ctypes.c_char_p), ("tcp_port", ctypes.c_int),
                ("remote_access", ctypes.c_int),
                ("devices_on", ctypes.c_uint64),
                ("devices_taken", ctypes.c_uint64)]


class FakeScript(WithFake):
    """The fake library by itself, without VICE."""

    def start(self, script):
        path = os.path.join(self.folder, "script")
        with open(path, "w") as f:
            f.write(script)
        self.calls = []
        self.host = Host(
            None,
            Host.READ(lambda _, clk: self.calls.append(("read", clk)) or 0x05),
            Host.PULL(lambda _, clk, p: self.calls.append(("pull", clk, p))),
            Host.LOG(lambda _, text: self.calls.append(text.decode())))
        # os.environ also changes the environment of this process's C library.
        with mock.patch.dict(os.environ, ML_FAKE_SCRIPT=path):
            self.library = ctypes.CDLL(self.fake)
            self.library.ml_run_until.restype = ctypes.c_uint64
            error = ctypes.create_string_buffer(200)
            result = self.library.ml_start(
                ctypes.byref(self.host),
                ctypes.byref(Config(1000, 985248, b"f", b"s", None, -1, 0,
                                    0, 0)),
                error, ctypes.c_size_t(len(error)))
        self.calls.clear()
        return result, error.value.decode()

    def run_until(self, clk):
        return self.library.ml_run_until(ctypes.c_uint64(clk))

    def test_script(self):
        self.assertEqual((0, ""), self.start(
            "# a comment\n\n10 pull ATN CLK\n20 read\n20 say two words\n"
            "50 pull -\n60 pull SRQ RESET DATA\n"))
        self.assertEqual(1010, self.run_until(1009))
        self.assertEqual([], self.calls)
        self.assertEqual(1050, self.run_until(1049))
        self.assertEqual(
            [("pull", 1010, 0x03), ("read", 1020), "fake: 20 read ATN DATA",
             "fake: 20 say two words"], self.calls)
        self.calls.clear()
        self.assertEqual(2**64 - 1, self.run_until(5000))
        self.assertEqual([("pull", 1050, 0), ("pull", 1060, 0x1C)], self.calls)
        self.calls.clear()
        for rate in (985248, 1022730):
            self.library.ml_restart(ctypes.c_uint64(6000),
                                    ctypes.c_double(rate))
        self.assertEqual(["fake: restart", ("pull", 6000, 0),
                          "fake: restart", "fake: clock_hz = 1022730",
                          ("pull", 6000, 0)], self.calls)

    def test_bad_script(self):
        for line in ("x read", "10", "10 pull", "10 pull FOO", "10 pull - ATN",
                     "10 read ATN", "10 jump", "5 read\n4 read"):
            with self.subTest(line=line):
                result, error = self.start(line + "\n")
                self.assertEqual(-1, result)
                self.assertEqual("bad line in the script: "
                                 + line.split("\n")[-1], error)


if __name__ == "__main__":
    unittest.main()
