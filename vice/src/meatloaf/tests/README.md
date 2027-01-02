# Tests of Meatloaf in VICE

They run `x64sc` without a display or sound and drive it through its binary
monitor. Python 3 (standard library only) and Linux.

    sudo apt install build-essential autoconf automake pkg-config flex byacc \
        dos2unix xa65 texinfo rsync git cc65 cmake
    vice/src/meatloaf/tests/build-vice.sh /tmp/build-vice
    git submodule update --init vice/src/meatloaf/firmware
    cmake -S vice/src/meatloaf -B /tmp/build-ml && cmake --build /tmp/build-ml
    python3 -m unittest discover -s vice/src/meatloaf/tests

Another build folder: set `VICE_BUILD` (VICE) or `MEATLOAF_BUILD` (the library)
to it for the tests. `test_devices.py`, `test_console.py` and `test_scan.py` run
`x64sc`; with `MEATLOAF_EXE=x64` they run `x64`. After an edit run
`build-vice.sh` again; it compiles only what changed (seconds). It builds from a
copy of the source in the build folder, so the repository stays clean. The
build leaves out `x128` and the other machines; name them after the folder to
build them too: `build-vice.sh /tmp/build-vice x128 vsid`. Delete the build
folder after a change to `configure` options.

| File | What it is |
|---|---|
| `build-vice.sh` | builds `x64sc`, `x64` and `c1541` |
| `vice.py` | `Vice`: one emulator, to run, look into and change. `Console`, `c1541()`, `build_fake()` |
| `test_off.py` | VICE starts, and the serial bus with Meatloaf off |
| `test_vice.py` | `vice.py` itself: snapshots, resets, settings, traces, `x64` |
| `test_loader.py` | switching Meatloaf on and off, and its settings |
| `test_bus.py` | Meatloaf on the serial bus: its lines and those of the drives and the C64, SRQ, resets, snapshots, switching off in the middle, also of a drive's run, and VICE's own drives beside it |
| `test_devices.py` | the real library: a C64 finds, loads from and resets its devices, beside a 1541 |
| `test_console.py` | the real library's console on a TCP port, and its log file |
| `test_scan.py` | `iec scan` finds VICE's own devices, also around a `LOAD` of the C64, and who answers when VICE takes a number or gives it back |
| `test_repeat.py` | the same run twice changes the bus lines at the same cycles |
| `measure_speed.py` | not a test: how fast VICE is with Meatloaf, for the table in `../README.md` |
| `fakelib.c` | a library that plays a script in place of Meatloaf; its comment tells how |
| `load.s` | the C64 program for the bus recordings |
| `c64/srqcount.s` | the C64 program that notes the cycle of every SRQ edge |
| `c64/finddev.s` | the C64 program that looks for the devices 4 to 30 |
| `baseline/` | recordings of the bus of unchanged VICE |
| `native/` | tests of the library's own code, without VICE: see `../CMakeLists.txt` |

## Writing a test

    with Vice(["-8", "disk.d64"]) as v:
        v.run_until_screen("READY.", 5_000_000)
        v.type('LOAD"*",8\n')

The emulated machine stands still between calls and moves only by emulated
cycles, so a test gives the same result on every run and on a busy PC. For
that, `vice.py` also turns off VICE's random start of RAM, its random delays and
the wobble of the drives. Options given to `Vice` win over these. When VICE
fails, the error shows the end of its log.

In `test_bus.py` the library is `fakelib.c`. The script says at which cycle it
pulls or reads lines; the log of VICE has what it read and what VICE told it:

    with self.vice(["3000000 pull ATN CLK", "3000200 read"]) as v:
        v.run(3_010_000 - v.cycles())
        self.assertEqual(["ATN CLK DATA"], reads(v.log))

Its cycles count from the switching on and never go back, also not when a reset
sets VICE's own clock to 6. `test_each_drive_type_answers_atn` skips the 2000,
4000 and CMD HD: VICE comes without their ROMs. Put them in `vice/data/DRIVES`
to test them too.

`test_lost_link` in `test_console.py` needs `iptables` and a user who may make a
network namespace (`unshare --user --net`). Without them it is skipped, but on
GitHub it fails.

With `-meatloaftcp 0` Meatloaf has a console on a free port, and
`v.console("iec state")` returns its answer. The machine runs meanwhile, or
there would be none. `Console` in `vice.py` is a connection for more than one
command.

With `-drive8idle 1` VICE's monitor cannot run a number of instructions, with or
without Meatloaf, so `run()` never returns. Use `run_freely()` there.

`stop_in_drive()` stops in the middle of a drive's run, where the library is
often on the stack. Each monitor command then runs that drive once more, with or
without Meatloaf, which leaves it ahead of the computer: `LOAD` fails until the
next reset. `fakelib.c` says "... while it runs" when VICE calls it there, which
it must never do.

## The bus recordings

`test_bus_is_unchanged` proves that VICE behaves as before while Meatloaf is
off. Each case loads the same 20-block file with the Kernal, then pulls ATN, CLK
and DATA in every combination, and VICE's monitor traces every access to
`$DD00`:

| Case | Devices | Accesses |
|---|---|---|
| `1541` | a 1541 on 8 | 1,321,078 |
| `1571-1581` | a 1571 on 8 and a 1581 on 9 | 2,432,880 |
| `1541-on-9` | only a 1541 on 9 | 1,320,168 |
| `iec-device-10` | VICE's IEC device on 10, a folder | 680,508 |
| `virtual` | a virtual device on 8; the Kernal is patched, so few accesses | 80 |

One access is one line:

    2177963 eea9 LDA $DD00 A:CF X:00 Y:04 N.-..I..

Cycle, address of the instruction, the instruction, then the registers and flags
after it. `A` is the value read or written. After `CMP $DD00` a `Z` in the flags
says that the value read was `A`.

A whole recording is over 60 MB. A file in `baseline/` has the first 1000
accesses in full, then one line for every 1000 more, with the cycle of the first
and a checksum of all of them, and last their number. So every access counts.

When the test fails it names the first difference and the file with every access
of that run. To find the exact access, trace unchanged VICE too:

    git worktree add --detach /tmp/vice-before 6dab92f
    cp -r vice/src/meatloaf /tmp/vice-before/vice/src/
    /tmp/vice-before/vice/src/meatloaf/tests/build-vice.sh /tmp/build-before
    VICE_BUILD=/tmp/build-before python3 vice/src/meatloaf/tests/test_off.py \
        --trace 1541 > /tmp/before.log
    cmp /tmp/before.log /tmp/bus-1541-....log       # the file the test named

The recordings were made from VICE 3.11, trunk r46552 (`6dab92f`). Record them
again only from a VICE without Meatloaf's changes, after a merge from VICE or a
change to `load.s`:

    VICE_BUILD=/tmp/build-before python3 vice/src/meatloaf/tests/test_off.py --record
