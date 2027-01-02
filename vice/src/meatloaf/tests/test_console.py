"""Meatloaf's consoles: the one on a TCP port and the log file.

They need the real library: see test_devices.py.
"""

import contextlib
import ctypes
import fcntl
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_devices import NO_DRIVE, READY, Library  # noqa: E402
from vice import Console, _free_port  # noqa: E402

PROMPT = Console.PROMPT
STATE = "jiffy[rx 0, tx 0"      # in every answer to "iec state"


def own_address():
    """This computer's address on its network, or None. Sends nothing."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        try:
            s.connect(("192.0.2.1", 9))
        except OSError:
            return None
        address = s.getsockname()[0]
        return None if address.startswith("127.") else address


def accepted_socket(pid, port, client):
    """A copy of the socket that process has for this client, or None. Linux."""
    libc = ctypes.CDLL(None, use_errno=True)
    process = os.pidfd_open(pid)
    try:
        for name in os.listdir("/proc/%d/fd" % pid):
            with contextlib.suppress(FileNotFoundError):
                if not os.readlink("/proc/%d/fd/%s"
                                   % (pid, name)).startswith("socket:"):
                    continue
            fd = libc.syscall(438, process, int(name), 0)   # pidfd_getfd
            if fd < 0:
                continue
            s = socket.socket(fileno=fd)
            with contextlib.suppress(OSError):
                if (s.family == socket.AF_INET and s.getsockname()[1] == port
                        and s.getpeername() == client):
                    return s
            s.close()
    finally:
        os.close(process)
    return None


class Consoles(Library):
    def skip_here(self, why):
        """This computer cannot run the test. GitHub's must be able to, or
        nobody would notice that the test no longer runs."""
        if "GITHUB_ACTIONS" in os.environ:
            self.fail("must not be skipped on GitHub: " + why)
        self.skipTest(why)

    def start(self, *args, port=0, **more):
        return self.vice(*NO_DRIVE, "-meatloaftcp", port, *args, **more)

    @contextlib.contextmanager
    def start_with_1541(self):
        """A scan then goes through all numbers, for a second or so."""
        with self.with_1541("-meatloaftcp", 0) as v:
            v.run_until_screen("READY.", READY)
            self.found(v)           # the Kernal has let go of CLK
            yield v


class Commands(Consoles):
    def test_commands(self):
        with self.start() as v, Console(v) as c:
            self.assertIn("Meatloaf", c.until())
            help_text = c.command("help")
            for name in ("help", "iec scan", "iec state", "iec send", "baud",
                         "exit"):
                self.assertIn(name, help_text)
            self.assertEqual("this console is VICE, it has no baud rate\r\n",
                             c.command("baud"))
            self.assertEqual("Unrecognized command\r\n", c.command("ls"))
            self.assertEqual("", c.command(""))
            self.assertIn(STATE, c.command("  iec   state "))
            self.assertIn("Usage: iec", c.command("iec"))
            self.assertIn("Usage: iec", c.command("iec dump 8"))
            self.assertIn("Invalid start device ID", c.command("iec scan 31"))
            self.assertEqual("queued 3 byte(s)\r\n",
                             c.command('iec send "a b"'))
            self.assertEqual("queued 2 byte(s)\r\n",
                             c.command("iec send 0x0102"))

    def test_exit(self):
        with self.start() as v:
            with Console(v) as c:
                c.until()
                c.send("exit\r\niec state\r\n")
                self.assertNotIn(STATE, c.until_closed())
            self.assertIn(STATE, v.console("iec state"))

    def test_split_and_long_lines(self):
        with self.start() as v, Console(v) as c:
            c.until()
            c.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            for part in ("iec", " sta", "te\r\n"):
                c.send(part)
                v.run(100_000)
            self.assertIn(STATE, c.until())
            self.assertEqual("line too long\r\n", c.command("x" * 5000))
            self.assertIn(STATE, c.command("iec state"))
            # Every way a program ends a line, and two lines at once.
            c.send("baud\nbaud\rbaud\r\0baud\r\n")
            for _ in range(4):
                self.assertIn("no baud rate", c.until())

    def test_telnet_options_ignored(self):
        with self.start() as v, Console(v) as c:
            c.until()
            c.send(b"\xff\xfb\x1f\xff\xfd\x03"              # WILL, DO
                   b"\xff\xfa\x1f\0\x50\0\x18\xff\xf0"      # a window's size
                   b"ba\xff\xf1ud\r\n")                     # NOP
            self.assertEqual("this console is VICE, it has no baud rate\r\n",
                             c.until())
            # An option in two packets
            c.send(b"ba\xff")
            v.run(100_000)
            c.send(b"\xfb")
            v.run(100_000)
            c.send(b"\x18ud\r\n")
            self.assertIn("no baud rate", c.until())


class Connections(Consoles):
    def test_port_zero_twice(self):
        with self.start() as a, self.start() as b:
            self.assertNotEqual(a.console_port(), b.console_port())
            for v in (a, b):
                self.assertIn("Meatloaf: TCP console on 127.0.0.1:%d\n"
                              % v.console_port(), v.log)
                self.assertIn("iec scan", v.console("help"))

    def test_port_in_use(self):
        with socket.socket() as other:
            other.bind(("127.0.0.1", 0))
            other.listen()
            port = other.getsockname()[1]
            with self.start(port=port) as v:
                self.assertIn("Meatloaf: TCP port %d is in use" % port, v.log)
                self.assertEqual(1, v.get_resource("Meatloaf"))
                v.run_until_screen("READY.", READY)
                self.assertIn(9, self.found(v))

    def test_no_console(self):
        with self.vice(*NO_DRIVE) as v:
            self.assertNotIn("TCP", v.log)

    def test_only_this_computer(self):
        address = own_address()
        if not address:
            self.skip_here("this computer is in no network")
        with self.start() as v:
            with self.assertRaises(ConnectionRefusedError):
                Console(v, address)

    def test_remote_access(self):
        address = own_address()
        if not address:
            self.skip_here("this computer is in no network")
        with self.start("-meatloafremote") as v:
            self.assertIn("Meatloaf: TCP console on 0.0.0.0:%d, open to other "
                          "computers\n" % v.console_port(), v.log)
            for a in (address, "127.0.0.1"):
                with Console(v, a) as c:
                    c.until()
                    self.assertIn(STATE, c.command("iec state"))

    def test_second_client_waits(self):
        with self.start() as v, Console(v) as first:
            first.until()
            with Console(v) as second:
                v.run(1_000_000)
                self.assertTrue(second.read())
                self.assertEqual(b"", second._received)
                self.assertIn(STATE, first.command("iec state"))
                first.close()
                second.until()
                self.assertIn(STATE, second.command("iec state"))

    def test_web_request_is_refused(self):
        """Any page in the browser can send one to a port of this computer."""
        def refused(c, data):
            c.send(data)
            self.assertNotIn(STATE, c.until_closed())

        with self.start() as v:
            for start in (b"POST / HTTP/1.1\r\n", b"GET /x HTTP/1.0\n",
                          b"GET /" + b"x" * 5000 + b" HTTP/1.1\r\n"):
                with self.subTest(start=start[:20]), Console(v) as c:
                    refused(c, start + b"\r\niec state\r\n")
            with Console(v) as c:       # in two packets
                c.send(b"POST / HTTP/1")
                v.run(100_000)
                refused(c, b".1\r\n\r\niec state\r\n")
            self.assertIn(STATE, v.console("iec state"))

    def test_ready_when_connected(self):
        """Who can connect can send a command at once."""
        port = _free_port()
        connected = []

        def connect():
            end = time.monotonic() + 30
            while time.monotonic() < end:
                s = socket.socket()
                try:
                    s.connect(("127.0.0.1", port))
                    s.sendall(b"iec state\r\n")
                    connected.append(s)
                    return
                except ConnectionRefusedError:
                    s.close()
                    time.sleep(0.001)

        thread = threading.Thread(target=connect)
        thread.start()
        with self.start(port=port) as v:
            thread.join()
            with connected[0] as s:
                s.setblocking(False)
                text = []

                def answered():
                    with contextlib.suppress(BlockingIOError):
                        text.append(s.recv(65536))
                    return STATE.encode() in b"".join(text)

                self.assertTrue(v.run_until(answered, 2_000_000), text)

    def test_client_leaves_during_command(self):
        with self.start_with_1541() as v:
            with Console(v) as c:
                c.until()
                c.send("iec scan\r\n")
                c.until("Scanning")
            self.assertIn(STATE, v.console("iec state"))

    def test_client_does_not_read(self):
        log = os.path.join(self.folder, "reads-nothing.log")
        with self.start("-meatloafconsolelog", log) as v:
            with Console(v, small_window=True) as c:
                # 20 MB of answers: more than the PC keeps for a connection.
                asked = b"help\r\n" * 60_000
                sent = 0
                for _ in range(2000):
                    with contextlib.suppress(BlockingIOError):
                        sent += c.socket.send(asked[sent:])
                    before = v.cycles()
                    v.run(20_000)
                    self.assertGreaterEqual(v.cycles() - before, 20_000)
                    with open(log) as f:
                        if "the client does not read" in f.read():
                            break
                else:
                    self.fail("still connected after %d bytes" % sent)
            self.assertIn(STATE, v.console("iec state"))

    def answers_that_wait(self, v, log):
        """How many answers to "help" the PC keeps for a client that does not
        read, and half of what Meatloaf keeps then."""
        with Console(v, small_window=True) as c:
            for count in range(20, 40_000, 20):
                c.send("help\r\n" * 20)
                v.run(40_000)
                with open(log) as f:
                    if "the client does not read" in f.read():
                        return count - 32 * 1024 // len(v.console("help"))
        self.fail("still connected")

    def test_answers_before_the_end(self):
        """All come, also if the client has not read them yet when it ends."""
        log = os.path.join(self.folder, "end.log")
        with self.start("-meatloafconsolelog", log) as v:
            answer = v.console("help") + PROMPT
            count = self.answers_that_wait(v, log)
            for name in ("exit", "half closed"):
                with self.subTest(name), Console(v, small_window=True) as c:
                    c.until()
                    for _ in range(count // 20):
                        c.send("help\r\n" * 20)
                        v.run(40_000)
                    if name == "exit":
                        c.send("exit\r\nbaud\r\n")
                    else:
                        c.socket.shutdown(socket.SHUT_WR)
                    v.run(100_000)
                    self.assertEqual(answer * (count // 20 * 20),
                                     c.until_closed())

    def test_end_without_reading(self):
        log = os.path.join(self.folder, "no-end.log")
        with self.start("-meatloafconsolelog", log) as v:
            count = self.answers_that_wait(v, log)
            with Console(v, small_window=True) as c:
                for _ in range(count // 20):
                    c.send("help\r\n" * 20)
                    v.run(40_000)
                c.send("exit\r\n")
                v.run(100_000)
                self.assertIn(STATE, v.console("iec state"))

    def test_lost_link_options(self):
        """A client that is gone without a word is noticed in half a minute."""
        with self.start() as v, Console(v) as c:
            c.until()
            s = accepted_socket(v._process.pid, v.console_port(),
                                c.socket.getsockname())
            if not s:
                self.skip_here("no way to look into the emulator's sockets")
            with s:
                def option(level, name):
                    return s.getsockopt(level, name)

                tcp = socket.IPPROTO_TCP
                self.assertEqual(1, option(socket.SOL_SOCKET,
                                           socket.SO_KEEPALIVE))
                self.assertEqual(10, option(tcp, socket.TCP_KEEPIDLE))
                self.assertEqual(5, option(tcp, socket.TCP_KEEPINTVL))
                self.assertEqual(4, option(tcp, socket.TCP_KEEPCNT))
                self.assertEqual(30_000, option(tcp, socket.TCP_USER_TIMEOUT))

    def test_reset_keeps_the_connection(self):
        """The port stays the same, or 0 would give a new one each time."""
        with self.start_with_1541() as v, Console(v) as c:
            c.until()
            # In the middle of a command: a new prompt says that it ended.
            c.send("iec scan\r\n")
            c.until("Scanning")
            port = v.console_port()
            v.reset()
            self.assertEqual(" IEC devices in range 4-30 ...\r\n\r\n",
                             c.until())
            self.assertIn(STATE, c.command("iec state"))
            self.assertEqual(port, v.console_port())

    def test_clock_rate_keeps_the_connection(self):
        """And nothing that was set meanwhile, least of all remote access."""
        log = os.path.join(self.folder, "rate.log")
        with self.start("-meatloafconsolelog", log) as v, Console(v) as c:
            v.run_until_screen("READY.", READY)
            port = v.console_port()
            c.until()
            v.set_resource("MeatloafRemoteAccess", 1)
            v.set_resource("MeatloafTCPPort", _free_port())
            v.set_resource("MeatloafConsoleLog", log + "2")
            v.set_resource("MeatloafDevices", "9")
            with open(log) as f:
                before = f.read()
            self.assertIn("Devices: 4, 9,", before)
            v.set_resource("MachineVideoStandard", 2)
            v.run(100_000)
            self.assertIn("now runs at 1022730 cycles", v.log)
            self.assertIn(STATE, c.command("iec state"))
            self.assertEqual([str(port)],
                             re.findall(r"TCP console on 127.0.0.1:(\d+)\n",
                                        v.log))
            self.assertNotIn("open to other computers", v.log)
            with open(log) as f:
                after = f.read()
            self.assertTrue(after.startswith(before))
            self.assertGreater(after.count("Devices: 4, 9,"), 1)
            self.assertNotIn("Devices: 9\n", after)
            self.assertFalse(os.path.exists(log + "2"))
            # Switched on again it has the new settings.
            v.set_resource("MeatloafRemoteAccess", 0)
            v.set_resource("Meatloaf", 0)
            c.until_closed()
            v.set_resource("Meatloaf", 1)
            self.assertEqual(v.get_resource("MeatloafTCPPort"),
                             v.console_port())

    def test_switching_off_closes_it(self):
        with self.start() as v, Console(v) as c:
            c.until()
            port = v.console_port()
            v.set_resource("Meatloaf", 0)
            c.until_closed()
            with self.assertRaises(ConnectionRefusedError):
                Console(v)
            v.set_resource("MeatloafTCPPort", port)
            v.set_resource("Meatloaf", 1)
            self.assertEqual(port, v.console_port())
            self.assertIn(STATE, v.console("iec state"))

    def test_waits_while_paused(self):
        with self.start() as v, Console(v) as c:
            c.until()
            c.send("iec state\r\n")
            time.sleep(0.5)             # stopped in the monitor
            self.assertTrue(c.read())
            self.assertEqual(b"", c._received)
            v.resume()
            self.assertIn(STATE, c.until())
            v.stop()


def drop_packets(port):
    """From and to this port. Only in a network namespace of its own."""
    for side in ("--sport", "--dport"):
        subprocess.run(["iptables", "-A", "INPUT", "-p", "tcp", side,
                        str(port), "-j", "DROP"], check=True)


class LostLink(Consoles):
    """In a network of its own, which is gone with the process."""

    def test_lost_link(self):
        if "MEATLOAF_OWN_NETWORK" not in os.environ:
            self.run_in_own_network()
            return
        with socket.socket() as s:      # lo is down in a new network
            fcntl.ioctl(s, 0x8914, struct.pack("16sH14x", b"lo", 1))
        # One has nothing under way when the link goes, the other an answer.
        with self.start() as idle, self.start() as answering:
            with Console(idle) as a, Console(answering) as b:
                a.until()
                b.until()
                b.send("help\r\n")
                for c in (a, b):
                    drop_packets(c.socket.getsockname()[1])
                begin = time.monotonic()
                for v in (idle, answering):
                    with Console(v) as next_client:
                        next_client.until(timeout=60)
                        self.assertIn(STATE, next_client.command("iec state"))
                self.assertGreater(time.monotonic() - begin, 15)

    def run_in_own_network(self):
        own = ["unshare", "--user", "--map-root-user", "--net"]
        if not shutil.which("iptables") or not shutil.which("unshare") \
                or subprocess.run(own + ["iptables", "-L"],
                                  capture_output=True).returncode:
            self.skip_here("no network of its own, or no iptables")
        done = subprocess.run(
            own + [sys.executable, os.path.abspath(__file__),
                   "LostLink.test_lost_link"],
            env=dict(os.environ, MEATLOAF_OWN_NETWORK="1"),
            capture_output=True, text=True, timeout=200)
        self.assertEqual(0, done.returncode, done.stderr)


class Log(Consoles):
    def test_console_log(self):
        path = os.path.join(self.folder, "Protokoll ä ☕.log")
        with open(path, "w") as f:
            f.write("old\n")
        with self.start("-meatloafconsolelog", path) as v:
            def log():
                with open(path, encoding="utf-8") as f:
                    return f.read()

            v.run(1000)         # each line is there at once
            self.assertRegex(log(), r"^MEATLOAF CBM \S+ in VICE\n")
            self.assertIn("Devices: 4, 9, 10, 11, 12, 13, 14, 15, 29, 30\n",
                          log())
            with Console(v) as c:
                c.send("GET / HTTP/1.1\r\n")
                c.until_closed()
            self.assertIn("TCP console: web request refused\n", log())
            v.reset()
            v.run(100_000)
            self.assertEqual(2, log().count("MEATLOAF CBM"))
            self.assertNotIn("MEATLOAF CBM", v.log)     # also has its stdout

    def test_cannot_write_console_log(self):
        path = os.path.join(self.folder, "no folder", "log")
        with self.start("-meatloafconsolelog", path) as v:
            self.assertRegex(v.log, "Meatloaf: cannot write %s: .+"
                             % re.escape(path))
            self.assertIn(STATE, v.console("iec state"))


if __name__ == "__main__":
    unittest.main()
