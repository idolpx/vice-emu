# Meatloaf in VICE

[Meatloaf](https://github.com/idolpx/meatloaf) is a device for the serial bus of
Commodore computers. VICE can run it as a library: Meatloaf's own bus code then
sits on the emulated serial bus, on VICE's clock, beside VICE's own drives.
While Meatloaf is off, VICE behaves as it does without it.

This is stage 1 of the work: the bus. Meatloaf's drives and files are not in it
yet, see [What is left out](#what-is-left-out). It works in `x64sc` and `x64`.

A program that works here still needs a test with a real Meatloaf. The delays of
the board itself (flash, Wi-Fi, other interrupts) are not emulated.

## Building the library

You need Git, CMake 3.16 or newer and a C++17 compiler. In the folder of this
repository:

    git submodule update --init vice/src/meatloaf/firmware
    cmake -S vice/src/meatloaf -B /tmp/build-ml
    cmake --build /tmp/build-ml
    ctest --test-dir /tmp/build-ml

| System | Library | Compiler |
|---|---|---|
| Linux | `libmeatloaf.so` | GCC or Clang |
| Windows | `libmeatloaf.dll` | the one of MSYS2 (UCRT64), which also builds VICE. Add `-G Ninja` to the first `cmake`. Visual Studio is not tested |
| macOS | `libmeatloaf.dylib` | Xcode's command line tools |

VICE looks for the library next to its own program, then in its system file
directory. `-meatloaflib <file>` names another place. VICE itself builds without
the library and without the submodule.

## Options

| Option | Setting | What it does |
|---|---|---|
| `-meatloaf`, `+meatloaf` | `Meatloaf` | switches Meatloaf on or off (off at first) |
| `-meatloaflib <file>` | `MeatloafLibrary` | the library |
| `-meatloafdevices <numbers>` | `MeatloafDevices` | the device numbers Meatloaf uses, from 4 to 30, such as `4,8-11,30`. At first `4,8,9,16,30` |
| `-meatloaftcp <port>` | `MeatloafTCPPort` | TCP port of the console. -1: off (at first), 0: any free port |
| `-meatloafremote`, `+meatloafremote` | `MeatloafRemoteAccess` | allows remote access: other computers can reach the console, too. Off at first |
| `-meatloafconsolelog <file>` | `MeatloafConsoleLog` | writes the boot messages and the debug log to this file, which a board prints on its serial port |
| `-meatloaflinelog <file>` | `MeatloafLineLog` | writes every change of the bus lines to this file, with its cycle |
| `-meatloafflash <folder>` | `MeatloafFlashDir` | folder for Meatloaf's internal flash. Not used yet |
| `-meatloafsd <folder>` | `MeatloafSDDir` | folder for Meatloaf's SD card. Not used yet |

There is no settings page yet. Except for `Meatloaf` itself, a change takes
effect when Meatloaf is switched on again. If Meatloaf cannot start, it stays
off and VICE's log says why.

**A number belongs to VICE or to Meatloaf, never to both.** A number that VICE
uses for a drive, a printer or an IEC device is left alone by Meatloaf, also
when it is on Meatloaf's list. VICE has a drive 8 at first, so Meatloaf's first
drive is 9. When VICE gives a number back, Meatloaf takes it.

**Remote access has no password.** Everyone in your network can then use the
console. The firewall of your computer may ask or block.

## The console

    x64sc -meatloaf -meatloaftcp 2323
    telnet 127.0.0.1 2323

| Command | What it does |
|---|---|
| `help` | lists the commands |
| `iec scan [from [to]]` | looks for devices on the bus: VICE's drives and IEC devices |
| `iec state [reset]` | shows the state of the bus and its counters, or sets the counters to 0 |
| `iec send <text or 0xXX bytes>` | sends bytes to the computer on the SRQ line |
| `baud` | says that this console has no baud rate |
| `exit` | closes the connection |

One program can be connected at a time. The next one waits.

**A scan right after power-on is refused**, as with a real C64:

    The scan was not run: the bus is not idle (CLK is held low).

A C64 holds CLK low until it uses the bus for the first time. Type `LOAD"$",8`
on the C64, then scan. The devices found earlier are kept when a scan is refused.

**The console waits while VICE is paused** or stopped in its monitor, because it
runs on VICE's clock. A command typed while the C64 loads from Meatloaf is
answered after the load.

**Do not use the bus from the C64 while a scan runs.** `iec scan` waits up to 10
seconds for the end of a transfer between the C64 and another device. If the C64
or a device still holds ATN, CLK or DATA low then, the scan is refused and says
which. But when the C64 begins a `LOAD` while the scan is running, the scan can
stop early, and the `LOAD` can end with `?DEVICE NOT PRESENT`. Do both again. A
device that gives no status, such as a printer, counts only if it answers twice.
`answered once, then not again` is a drive that hangs, or the C64 itself, which
began to use the bus.

## From a script

With `-meatloaftcp 0` every VICE gets a port of its own, so several can run side
by side. The port is in VICE's log. It opens when Meatloaf is ready for
commands.

    import re, socket, subprocess, time

    vice = subprocess.Popen([
        "x64sc", "-default", "-warp", "-meatloaf", "-meatloaftcp", "0",
        "-logtofile", "-logfile", "vice.log",
        # Ends the "bus is not idle":
        "-keybuf", "open1,8,15:print#1:close1\\n"])
    port = None
    while port is None:
        time.sleep(0.1)
        try:
            with open("vice.log") as log:
                port = re.search(r"TCP console on [\d.]+:(\d+)", log.read())
        except FileNotFoundError:
            pass

    def until_prompt():
        text = b""
        while not text.endswith(b"meatloaf[/]# "):
            text += console.recv(4096)
        return text.decode()

    console = socket.create_connection(("127.0.0.1", int(port[1])))
    until_prompt()
    answer = "not idle"
    while "not idle" in answer:
        console.sendall(b"iec scan\r\n")
        answer = until_prompt()
    print(answer)
    vice.kill()

For tests that must give the same result every time, use `tests/vice.py`. It
runs the C64 by cycles and not by time: see [tests/README.md](tests/README.md).
Two runs with the same input change the bus lines at the same cycles, as long as
nothing is connected to the console.

## Snapshots

A snapshot does not contain Meatloaf. Loading one, or rewinding, makes Meatloaf
let go of the bus and start again, as after power-on. A transfer that was
running is lost.

## Speed

Measured with `tests/measure_speed.py` on a virtual machine with an Intel Xeon at
2.10 GHz, under Linux, with `x64sc` for a PAL C64 and without picture and sound.
Each figure is the median of five runs of 5 seconds, with the lowest and highest
beside it.

| Meatloaf | Warp | Speed | Processor at normal speed |
|---|---|---|---|
| Off, idle | 11.1 (6.3 to 12.8) | 100% | 12.1% (10.2 to 13.1) |
| On, idle | 10.1 (8.7 to 11.5) | 100% | 13.2% (12.2 to 14.6) |
| Off, idle, IEC device on 11 | 10.1 (6.9 to 12.4) | 100% | 11.4% (10.9 to 12.2) |
| On, idle, IEC device on 11 | 10.1 (7.0 to 11.1) | 100% | 12.7% (11.7 to 15.6) |
| Off, `LOAD` from the 1541 | 9.4 (5.3 to 9.8) | 100% | 14.2% (12.8 to 16.8) |
| On, `LOAD` from the 1541 | 7.4 (5.4 to 7.6) | 100% | 16.3% (13.9 to 17.8) |
| On, `LOAD` from Meatloaf | 2.0 (1.6 to 2.0) | 100% | 61.3% (60.4 to 69.8) |
| On, `LOAD` from Meatloaf, IEC device on 11 | 2.0 (1.6 to 2.0) | 100% | 62.5% (56.3 to 72.8) |

"Warp" is how many times faster than a C64 it runs with warp on. "Processor at
normal speed" is the share of one processor core.

- An idle Meatloaf costs 1 to 2 % of a core.
- A `LOAD` from Meatloaf runs at full speed, but takes about half a core more on
  this computer. Meatloaf looks at the bus lines up to once per cycle then.
- Only the standard `LOAD` of the C64's own Kernal was measured. JiffyDOS was
  not.

## What is left out

Stage 1 is for work on the bus. In it, every Meatloaf device answers with a
status (`73,MEATLOAF ...`) and has one file, `TEST`, with 1024 bytes that go to
`$C000`. Not there yet:

- Meatloaf's drives, disk images, printer and clock, files in the flash and SD
  folders, saving, and fast loaders for them
- the settings page, the serial console window and ready-made downloads
- the web server and WebDAV, all network access, and WiC64
- the parallel cable (DolphinDOS, SpeedDOS) and the modem on the user port
- Fast Serial with VICE's 1571 and 1581
- the VIC-20, Plus/4 and C128

The plan for these is in Meatloaf's repository:
`docs/superpowers/specs/2027-01-01-meatloaf-in-vice-design.md`.

## For developers

| | |
|---|---|
| `ml_vice_api.h` | the functions of the library. VICE and Meatloaf share nothing else |
| `../iecbus/meatloaf-bridge.c` | VICE's side: loads the library, runs it up to a cycle, puts its pulls on the lines |
| `port/` | what a board has and a PC has not: clock, pins, tasks, consoles |
| `firmware/` | Meatloaf itself, as a Git submodule at one fixed commit |
| `third_party/` | minicoro, which switches between tasks |
| `tests/` | the tests, and how to run them |

Meatloaf has its own clock in nanoseconds, tied to VICE's cycles. Only waiting,
reading the clock (100 ns) and touching a pin (100 ns) take time there. What
only VICE needs in Meatloaf's own files is inside `#ifdef MEATLOAF_VICE`.

To use a newer Meatloaf, move the submodule to its commit, build, run all tests
and commit the submodule:

    git -C vice/src/meatloaf/firmware fetch origin main
    git -C vice/src/meatloaf/firmware checkout FETCH_HEAD

GitHub runs the tests for every pull request that touches these files
(`.github/workflows/meatloaf-tests.yml`).
