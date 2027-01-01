# Meatloaf - A Commodore 64/128 multi-device emulator
# https://github.com/idolpx/meatloaf
# Copyright(C) 2027 James Johnston
#
# Meatloaf is free software : you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# Meatloaf is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with Meatloaf. If not, see <http://www.gnu.org/licenses/>.

"""Starts a VICE emulator without a display and drives it for the tests.

    with Vice(["-8", "disk.d64"]) as v:
        v.run_until_screen("READY.", 5_000_000)
        v.type('LOAD"*",8\n')
        ...

The emulated machine stands still between calls. Only the run methods move it,
by a number of emulated cycles and never by time on the PC, so the same calls
give the same result on every run and under any load. resume() and stop() are
for the tests that do need it to run freely.
"""

import ctypes
import errno
import os
import random
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.abspath(os.path.join(HERE, "..", "..", "..", "data"))
PROGRAMS = os.path.join(os.environ.get("VICE_BUILD", "/tmp/build-vice"), "src")

# Commands and events of the binary monitor (vice.texi, "Binary monitor").
MEM_GET, MEM_SET = 0x01, 0x02
CHECKPOINT_INFO, CHECKPOINT_SET, CHECKPOINT_DELETE = 0x11, 0x12, 0x13
REGISTERS_GET = 0x31
DUMP, UNDUMP = 0x41, 0x42
RESOURCE_GET, RESOURCE_SET = 0x51, 0x52
JAM, STOPPED, RESUMED = 0x61, 0x62, 0x63
STEP, KEYBOARD_FEED = 0x71, 0x72
PING, BANKS, REGISTERS, CPUHISTORY = 0x81, 0x82, 0x83, 0x86
EXIT, QUIT, RESET = 0xAA, 0xBB, 0xCC
EVENT = 0xFFFFFFFF
LOAD, STORE, EXEC = 1, 2, 4

ERRORS = {
    0x01: "no such object", 0x02: "invalid memory space",
    0x80: "wrong command length", 0x81: "invalid parameter",
    0x82: "unknown API version", 0x83: "unknown command",
    0x8F: "the command failed",
}


class ViceError(Exception):
    """VICE did not do what was asked. Shows the end of its log."""


def program_path(name):
    """A program of the build in $VICE_BUILD (default /tmp/build-vice)."""
    path = name if os.path.dirname(name) else os.path.join(PROGRAMS, name)
    if not os.access(path, os.X_OK):
        raise ViceError("%s is missing: run build-vice.sh <build-dir> and set "
                        "VICE_BUILD to <build-dir>" % path)
    return path


def x64sc_path():
    return program_path("x64sc")


def c1541(*args):
    """Runs c1541 and returns what it printed."""
    command = [program_path("c1541")] + [str(a) for a in args]
    done = subprocess.run(command, stdin=subprocess.DEVNULL, timeout=60,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    text = done.stdout.decode("utf-8", "replace")
    if done.returncode:
        raise ViceError("%s failed:\n%s" % (" ".join(command), text))
    return text


def build_fake(folder, *defines):
    """Compiles fakelib.c, a library that stands in for Meatloaf. Returns its
    path. Defines: "FAKE_VERSION=2", "FAKE_WITHOUT_RESTART"."""
    path = os.path.join(folder, "libmeatloaf.so")
    subprocess.run(
        ["cc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC"]
        + ["-D" + d for d in defines]
        + ["-o", path, os.path.join(HERE, "fakelib.c")], check=True)
    return path


def _die_with_parent():
    """Linux: a killed test run must not leave VICE running at full speed."""
    if sys.platform == "linux":
        ctypes.CDLL(None).prctl(1, signal.SIGKILL, 0, 0, 0)  # PR_SET_PDEATHSIG


def _free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Console:
    """One connection to Meatloaf's TCP console. The emulated machine runs
    while this waits for text, unless it runs freely anyway."""

    PROMPT = "meatloaf[/]# "

    def __init__(self, vice, address="127.0.0.1", small_window=False):
        self._vice = vice
        self._received = b""
        self.socket = socket.socket()
        if small_window:
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        self.socket.settimeout(5)
        try:
            self.socket.connect((address, vice.console_port()))
        except OSError:
            self.socket.close()
            raise
        self.socket.setblocking(False)

    def __enter__(self):
        return self

    def __exit__(self, *exception):
        self.close()

    def close(self):
        self.socket.close()

    def send(self, data):
        self.socket.sendall(data.encode() if isinstance(data, str) else data)

    def read(self):
        """Takes what has come. False if Meatloaf has closed the connection."""
        try:
            while True:
                data = self.socket.recv(1 << 16)
                if not data:
                    return False
                self._received += data
        except BlockingIOError:
            return True
        except ConnectionError:
            return False

    def until(self, text=PROMPT, timeout=30):
        """The text up to this one, which is taken too."""
        end = time.monotonic() + timeout
        wanted = text.encode()
        while wanted not in self._received:
            if not self.read() and wanted not in self._received:
                raise self._vice._error("the console closed the connection "
                                        "after %r" % self._received)
            if time.monotonic() > end:
                raise self._vice._error("no %r from the console, only %r"
                                        % (text, self._received))
            self._vice.let_run()
        before, self._received = self._received.split(wanted, 1)
        return before.decode()

    def until_closed(self, timeout=30):
        """The text up to the end of the connection."""
        end = time.monotonic() + timeout
        while self.read():
            if time.monotonic() > end:
                raise self._vice._error("the console did not close the "
                                        "connection")
            self._vice.let_run()
        return self._received.decode()

    def command(self, line, timeout=30):
        """The answer to a command, without the prompt after it."""
        self.send(line + "\r\n")
        return self.until(timeout=timeout)


class Vice:
    """One running emulator. Several can run at once.

    args            more command line options; they win over the ones here
    exe             x64sc, x64, or the path of a program
    timeout         seconds on the PC without an answer before giving up
    monitor_script  monitor commands (text) to run before the first cycle
    """

    def __init__(self, args=(), exe="x64sc", timeout=60, monitor_script=""):
        self.args = [str(a) for a in args]
        self.exe = exe
        self.timeout = timeout
        self.monitor_script = monitor_script
        self.stopped = False
        self._process = self._socket = self._folder = None
        self._request = 0
        self._received = b""
        self._banks = None

    # Starting and ending

    def __enter__(self):
        try:
            for attempts_left in (2, 1, 0):
                self._folder = tempfile.mkdtemp(prefix="vice-test-")
                if self._start():
                    return self
                if not attempts_left:
                    raise self._error("VICE ended before it was ready")
                self._end()
        except BaseException:
            self._end()
            raise

    def __exit__(self, *exception):
        self._end()

    def _command(self, port):
        options = [
            program_path(self.exe), "-default", "-directory", DATA,
            "-logfile", self._path("vice.log"), "-logtofile", "+logtostdout",
            "-sounddev", "dummy", "+sound", "+drivesound", "-warp", "-pal",
            # Nothing may differ from one run to the next.
            "-seed", "1", "+autostart-delay-random",
            "-raminitstartrandom", "0", "-raminitrepeatrandom", "0",
            "-raminitrandomchance", "0",
        ]
        for unit in range(8, 12):
            options += ["-drive%drpm" % unit, "30000",
                        "-drive%dwobbleamplitude" % unit, "0"]
        return options + self.args + [
            "-monlogname", self._path("monitor.log"), "-monlog",
            "-binarymonitoraddress", "ip4://127.0.0.1:%d" % port,
            "-binarymonitor", "-moncommands", self._path("commands")]

    def _start(self):
        """Starts VICE and stops it at the first chance, which is always the
        same cycle. Returns False if it could not get the port, for a retry.

        The commands file is a pipe. VICE opens it after the monitor's port,
        and waits for its contents before the first cycle. By then this side
        has connected and sent a command, so VICE finds both at the first
        frames, however slow the PC is.
        """
        os.mkfifo(self._path("commands"))
        # Settings of the person running the tests must not be read.
        home = dict(os.environ, HOME=self._folder)
        for name in ("XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME",
                     "XDG_DATA_HOME"):
            home[name] = self._path(name)
            os.makedirs(os.path.join(home[name], "vice"))
        port = _free_port()
        with open(self._path("output"), "wb") as output:
            self._process = subprocess.Popen(
                self._command(port), env=home, stdin=subprocess.DEVNULL,
                stdout=output, stderr=subprocess.STDOUT,
                start_new_session=True, preexec_fn=_die_with_parent)
        end = time.monotonic() + self.timeout
        while True:
            try:
                pipe = os.open(self._path("commands"),
                               os.O_WRONLY | os.O_NONBLOCK)
                break
            except OSError as e:
                if e.errno != errno.ENXIO:
                    raise
            if self._process.poll() is not None:
                if "listening socket" in self.log:
                    return False
                raise self._error("VICE ended at the start")
            if time.monotonic() > end:
                raise self._error("VICE did not start")
            time.sleep(0.005)
        with os.fdopen(pipe, "w") as commands:
            try:
                self._socket = socket.create_connection(
                    ("127.0.0.1", port), self.timeout)
            except ConnectionRefusedError:
                return False
            self._socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self._send(PING)
            commands.write(self.monitor_script.rstrip("\n") + "\n"
                           if self.monitor_script else "")
        self._wait_until_stopped()
        self._answer(PING, self._request)
        return True

    def _end(self):
        if self._socket:
            self._socket.close()
            self._socket = None
        if self._process:
            if self._process.poll() is None:
                # Its own session, so this takes along anything it started.
                try:
                    os.killpg(self._process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            self._process.wait()
            self._process = None
        if self._folder:
            self._last_log = self.log
            shutil.rmtree(self._folder, ignore_errors=True)
            self._folder = None

    def _path(self, name):
        return os.path.join(self._folder, name)

    def _read(self, name):
        try:
            with open(self._path(name), "rb") as f:
                return f.read().decode("utf-8", "replace")
        except FileNotFoundError:
            return ""

    @property
    def log(self):
        """VICE's log so far. Still there after the emulator has ended."""
        if not self._folder:
            return getattr(self, "_last_log", "")
        # VICE writes each line of its log file at once, but what it prints
        # (start-up errors) only when it ends.
        return self._read("vice.log") + self._read("output")

    @property
    def monitor_log(self):
        """What the monitor printed: traces, and answers to monitor_script.
        While the machine runs freely, the last few KB may be missing."""
        if self.stopped:
            # VICE keeps the end in a buffer. Setting the name closes the
            # file, which writes that out, and opens it again to append.
            self.set_resource("MonitorLogFileName", self._path("monitor.log"))
        return self._read("monitor.log")

    def _error(self, text):
        code = self._process.poll() if self._process else None
        if code is not None:
            text += " (exit code %d)" % code
        # Every step() leaves lines from the monitor, which only hide the rest.
        lines = [line for line in self.log.splitlines()
                 if line.strip() and not line.startswith("Monitor:")]
        tail = "\n".join(lines[-40:])
        return ViceError("%s\n--- end of the VICE log ---\n%s" % (text, tail))

    @property
    def pid(self):
        return self._process.pid

    # Meatloaf's console

    def console_port(self):
        """The port of Meatloaf's TCP console, from the log."""
        found = re.findall(r"TCP console on [\d.]+:(\d+)", self.log)
        if not found:
            raise self._error("Meatloaf has no TCP console")
        return int(found[-1])

    def console(self, line, timeout=30):
        """The answer of Meatloaf's console to one command."""
        with Console(self) as console:
            console.until(timeout=timeout)
            return console.command(line, timeout)

    # Binary monitor

    def _send(self, command, body=b""):
        self._request += 1
        try:
            self._socket.sendall(struct.pack(
                "<BBIIB", 2, 2, len(body), self._request, command) + body)
        except OSError as e:
            raise self._error("no connection to VICE: %s" % e) from None
        return self._request

    def _receive(self, count):
        while len(self._received) < count:
            try:
                data = self._socket.recv(1 << 20)
            except socket.timeout:
                raise self._error("no answer from VICE for %s seconds"
                                  % self.timeout) from None
            except OSError as e:
                raise self._error("no connection to VICE: %s" % e) from None
            if not data:
                try:
                    self._process.wait(5)
                except subprocess.TimeoutExpired:
                    pass
                raise self._error("VICE closed the connection")
            self._received += data
        data = self._received[:count]
        self._received = self._received[count:]
        return data

    def _next(self):
        """The next answer or event: (type, error, request, body)."""
        stx, _, length, kind, error, request = struct.unpack(
            "<BBIBBI", self._receive(12))
        if stx != 2:
            raise self._error("the answers from VICE make no sense")
        body = self._receive(length)
        if request == EVENT:
            if kind == STOPPED:
                self.stopped = True
            elif kind == RESUMED:
                self.stopped = False
            elif kind == JAM:
                raise self._error("the C64 or a drive ran into a JAM")
        return kind, error, request, body

    def _answer(self, command, wanted):
        while True:
            _, error, request, body = self._next()
            if request != wanted:
                continue
            if error:
                raise self._error("monitor command $%02x: %s" % (
                    command, ERRORS.get(error, "error $%02x" % error)))
            return body

    def _ask(self, command, body=b""):
        if not self.stopped:
            raise ViceError("the machine is running: call stop() first")
        return self._answer(command, self._send(command, body))

    def _wait_until_stopped(self):
        while not self.stopped:
            self._next()

    def _run(self, command, body=b""):
        """A command that lets the machine go on, until it stands still."""
        request = self._send(command, body)
        while self.stopped:
            _, error, answered, _ = self._next()
            if answered == request and error:
                raise self._error("monitor command $%02x: %s" % (
                    command, ERRORS.get(error, "error $%02x" % error)))
        self._wait_until_stopped()

    # Running

    def step(self, instructions=1):
        """Runs a number of instructions of the computer's processor."""
        if not self.stopped:
            raise ViceError("the machine is running: call stop() first")
        while instructions > 0:
            count = min(instructions, 0xFFFF)
            self._run(STEP, struct.pack("<BH", 0, count))
            instructions -= count

    def run(self, cycles):
        """Runs at least this many cycles, and only a few more. Returns how
        many. A reset or snapshot on the way does not confuse it."""
        done = 0
        now = self.cycles()
        while done < cycles:
            # No instruction takes more than 8 cycles by itself. One that has
            # to wait for the VIC takes longer, hence "a few more".
            self.step(max(1, (cycles - done) // 8))
            before, now = now, self.cycles()
            done += now - before if now >= before else now
        return done

    def run_until(self, condition, max_cycles, slice_cycles=20_000):
        """Runs until condition() is true, looking every slice_cycles."""
        done = 0
        while not condition():
            if done >= max_cycles:
                return False
            done += self.run(min(slice_cycles, max_cycles - done))
        return True

    def let_run(self):
        """A little more, for something outside that waits for the machine."""
        if self.stopped:
            self.run(20_000)
        else:
            time.sleep(0.005)

    def run_until_screen(self, text, max_cycles):
        """Runs until the text is on the screen. Returns the screen."""
        if not self.run_until(lambda: text in self.screen(), max_cycles):
            raise self._error("%r did not appear within %d cycles. The "
                              "screen:\n%s" % (text, max_cycles,
                                               self.screen()))
        return self.screen()

    def resume(self):
        """Lets the machine run freely, until stop()."""
        self._ask(EXIT)
        while self.stopped:
            self._next()

    def stop(self):
        """Stops a freely running machine, at whatever cycle it is."""
        if not self.stopped:
            request = self._send(PING)
            self._wait_until_stopped()
            self._answer(PING, request)

    def run_freely(self, condition):
        """Runs until condition() is true, stopping now and then to look,
        at whatever cycle that is."""
        end = time.monotonic() + self.timeout
        while not condition():
            if time.monotonic() > end:
                raise self._error("still not so after %g s. The screen:\n%s"
                                  % (self.timeout, self.screen()))
            self.resume()
            time.sleep(0.05)
            self.stop()

    def stop_in_drive(self, unit=8):
        """Runs until the drive's processor is at its next instruction, and
        stops right there, in the middle of what the computer does. After it
        use resume() and stop(), or run_freely(), before run() and step()."""
        checkpoint = self._checkpoint(0, 0xFFFF, EXEC, stop=True,
                                      memory=unit - 7)
        self._run(EXIT)
        self._ask(CHECKPOINT_DELETE, checkpoint)

    def reset(self, power=False):
        """Resets the computer (power: off and on again). The screen is
        cleared at once, so that run_until_screen() waits for the new one."""
        self._ask(MEM_SET, struct.pack("<BHHBH", 0, *self._screen_range(), 0,
                                       self._bank("ram")) + b" " * 1000)
        # The command makes the machine run. Stop it at its next instruction.
        checkpoint = self._checkpoint(0, 0xFFFF, EXEC, stop=True)
        self._run(RESET, bytes([1 if power else 0]))
        self._ask(CHECKPOINT_DELETE, checkpoint)
        self.step(2)

    def quit(self):
        """Ends the emulator as its user would. The log stays."""
        self._ask(QUIT)
        self._process.wait(self.timeout)
        if self._process.returncode:
            raise self._error("VICE did not end well")

    def _checkpoint(self, first, last, operations, stop, memory=0):
        """memory: 0 = the computer's, 1 to 4 = those of drives 8 to 11"""
        body = self._ask(CHECKPOINT_SET, struct.pack(
            "<HHBBBBB", first, last, stop, 1, operations, 0, memory))
        return body[:4]

    def trace(self, first, last=None, operations=LOAD | STORE):
        """Has the monitor print every access to these addresses to
        monitor_log. Returns a handle for end_trace()."""
        return self._checkpoint(first, first if last is None else last,
                                operations, stop=False)

    def end_trace(self, handle):
        self._ask(CHECKPOINT_DELETE, handle)

    # Looking and changing

    def cycles(self):
        """The machine's own clock, where the last instruction began. It goes
        back to 6 on a reset, and jumps when a snapshot is loaded."""
        body = self._ask(CPUHISTORY, struct.pack("<BI", 0, 1))
        count, = struct.unpack_from("<I", body)
        if not count:
            return 0
        at = 5                              # the item's size comes first
        registers, = struct.unpack_from("<H", body, at)
        at += 2
        for _ in range(registers):
            at += 1 + body[at]
        return struct.unpack_from("<Q", body, at)[0]

    def registers(self):
        """The processor's registers by name: PC, A, X, Y, SP, FL, ..."""
        names, at = {}, 2
        body = self._ask(REGISTERS, b"\0")
        for _ in range(struct.unpack_from("<H", body)[0]):
            number, length = body[at + 1], body[at + 3]
            names[number] = body[at + 4:at + 4 + length].decode("ascii")
            at += 1 + body[at]
        values, at = {}, 2
        body = self._ask(REGISTERS_GET, b"\0")
        for _ in range(struct.unpack_from("<H", body)[0]):
            values[names.get(body[at + 1])], = struct.unpack_from(
                "<H", body, at + 2)
            at += 1 + body[at]
        return values

    def _bank(self, name):
        if self._banks is None:
            self._banks, at = {}, 2
            body = self._ask(BANKS)
            for _ in range(struct.unpack_from("<H", body)[0]):
                size, number, length = struct.unpack_from("<BHB", body, at)
                text = body[at + 4:at + 4 + length].decode("ascii")
                self._banks[text] = number
                at += 1 + size
        return self._banks[name]

    def mem(self, address, length, bank="cpu"):
        """Memory as the processor sees it, or in another bank ("ram", "io").
        Reading has no side effects on the machine."""
        if not length:
            return b""
        body = self._ask(MEM_GET, struct.pack(
            "<BHHBH", 0, address, address + length - 1, 0, self._bank(bank)))
        return body[2:]

    def set_mem(self, address, data, bank="ram"):
        self._ask(MEM_SET, struct.pack(
            "<BHHBH", 0, address, address + len(data) - 1, 0,
            self._bank(bank)) + bytes(data))

    def _screen_range(self):
        start = self.mem(0x0288, 1)[0] << 8
        return start, start + 999

    def screen(self):
        """The text screen: 25 lines, without spaces at their ends."""
        codes = self.mem(self._screen_range()[0], 1000, "ram")
        lower = self.mem(0xD018, 1, "io")[0] & 2
        text = "".join(_screen_character(c & 0x7F, lower) for c in codes)
        return "\n".join(text[i:i + 40].rstrip() for i in range(0, 1000, 40))

    def type(self, text):
        """Types on the keyboard. A string's letters come without shift and
        "\\n" is RETURN; bytes are sent as they are, as PETSCII. The machine
        takes them from its keyboard buffer as it runs."""
        if isinstance(text, str):
            text = text.replace("\n", "\r").upper().encode("ascii")
        for i in range(0, len(text), 200):
            part = text[i:i + 200]
            self._ask(KEYBOARD_FEED, bytes([len(part)]) + part)

    def load_prg(self, path, run=True):
        """Puts a program in memory, without any drive or the serial bus.
        run: starts it with RUN, or SYS if it is not at the BASIC start. The
        machine must be at READY."""
        with open(path, "rb") as f:
            data = f.read()
        start, = struct.unpack_from("<H", data)
        data = data[2:]
        self.set_mem(start, data)
        basic, = struct.unpack("<H", self.mem(0x2B, 2))
        if start == basic:
            # End of the program = start of variables, arrays and free memory.
            self.set_mem(0x2D, struct.pack("<H", start + len(data)) * 3)
        if run:
            self.type("RUN\n" if start == basic else "SYS%d\n" % start)

    def get_resource(self, name):
        """The value of a VICE setting: an int or a string."""
        body = self._ask(RESOURCE_GET, _counted(name))
        value = body[2:2 + body[1]]
        if body[0] == 0:
            return value.decode("utf-8")
        return struct.unpack("<i", value)[0]

    def set_resource(self, name, value):
        """Changes a VICE setting while the machine stands still."""
        if isinstance(value, int):
            body = b"\1" + _counted(name) + struct.pack("<Bi", 4, value)
        else:
            body = b"\0" + _counted(name) + _counted(value)
        try:
            self._ask(RESOURCE_SET, body)
        except ViceError as e:
            raise ViceError("%s = %r: %s" % (name, value, e)) from None

    def save_snapshot(self, path):
        """Saves the machine's state, with the contents of the disks."""
        self._ask(DUMP, b"\0\1" + _counted(os.path.abspath(path)))

    def load_snapshot(self, path):
        """Goes back (or on) to a saved state, and one instruction further:
        until then cycles() would tell the time from before the load."""
        self.undump(path)
        self.step()

    def undump(self, path):
        """Only loads the state."""
        self._ask(UNDUMP, _counted(os.path.abspath(path)))


def _counted(text):
    data = os.fsencode(text)
    if len(data) > 255:
        raise ValueError("longer than 255 bytes: %r" % text)
    return bytes([len(data)]) + data


def _screen_character(code, lower):
    if code == 0:
        return "@"
    if code < 27:
        return chr(code + (96 if lower else 64))
    if code < 32:
        return "[£]^_"[code - 27]
    if code < 64:
        return chr(code)
    if lower and 65 <= code <= 90:
        return chr(code)
    return " " if code == 96 else "\N{REPLACEMENT CHARACTER}"
