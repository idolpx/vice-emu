/* Tests of port/devices.cpp: the bus task leaves time to others, with the
   firmware's own bus code and host mode. */

#include "testing.h"

#include "devices.h"

#include "IECBusHandler.h"
#include "IECHost.h"
#include "ml_arduino.h"

constexpr uint64_t US = 1000, MS = 1000000;
constexpr uint8_t ATN = ML_LINE_ATN, CLK = ML_LINE_CLK, DATA = ML_LINE_DATA;

/* ---- a drive on the bus ---- */

/* It answers Meatloaf as soon as a line changes. */
struct Drive {
    uint8_t number;
    bool holdsData;         /* after LISTEN; if not, only TALK finds it */
    uint8_t last = 0, byte = 0;
    int bits = -1;          /* -1: waits until the sender is ready */
    bool listens = false, talks = false;
    std::vector<uint8_t> got = {};

    void operator()(uint8_t pulls)
    {
        uint8_t changed = pulls ^ last;
        last = pulls;
        if (changed & ATN) {
            bus->computer = 0;
            if (pulls & ATN) bus->computer = DATA;
            else if (listens && holdsData) bus->computer = DATA;
            else if (talks) bus->computer = CLK;
            bits = -1;
        } else if ((pulls & ATN) && (changed & CLK)) {
            if (!(pulls & CLK)) {
                if (bits < 0) { bus->computer = 0; byte = 0; }
                else byte = (uint8_t)(byte >> 1 | (pulls & DATA ? 0 : 0x80));
                bits++;
            } else if (bits == 8) {
                bus->computer = DATA;
                bits = -1;
                command();
            }
        }
    }

    void command()
    {
        got.push_back(byte);
        if ((byte & 0xE0) == 0x20) listens = (byte & 0x1F) == number;
        if ((byte & 0xE0) == 0x40) talks = (byte & 0x1F) == number;
    }
};

/* Runs in a task as urgent as the console's, with Meatloaf's own devices there. */
static bool inHostMode(std::function<void(IECHost &)> what, uint64_t maxNs)
{
    bool done = false;
    mlDevicesStart(1 << 9, 0);
    task("console", 5, [&] {
        IECHost host(IEC);
        vTaskDelay(5);
        what(host);
        done = true;
    });
    mlTasksRunUntilNs(maxNs);
    CHECK(!mlTasksOff());
    return done;
}

TEST(host_atn_test)
{
    Meatloaf m(PAL);
    bus->onPull = Drive{ 8, true };
    IECLineLevels l{};
    CHECK(inHostMode([&](IECHost &host) { l = host.atnTest(5); }, 1000 * MS));
    CHECK(l.idle && l.atn && !l.clk && l.data);
    EQUAL(0, bus->pulls);
}

TEST(host_atn_test_without_a_drive)
{
    Meatloaf m(PAL);
    IECLineLevels l{};
    CHECK(inHostMode([&](IECHost &host) { l = host.atnTest(5); }, 1000 * MS));
    CHECK(l.idle && l.atn && !l.data);
    EQUAL(0xFFFFFFFF, l.ackUs);
}

static void probe(uint8_t number, bool holdsData, bool found)
{
    Meatloaf m(PAL);
    auto drive = std::make_shared<Drive>(Drive{ number, holdsData });
    bus->onPull = [drive](uint8_t pulls) { (*drive)(pulls); };
    bool present = !found;
    CHECK(inHostMode([&](IECHost &host) { present = host.probeDevice(8); }, 3000 * MS));
    EQUAL(found, present);
    CHECK(!drive->got.empty() && drive->got[0] == 0x28);
    EQUAL(0, bus->pulls);
}

TEST(host_probe_present) { probe(8, true, true); }
TEST(host_probe_present_by_talk) { probe(8, false, true); }
TEST(host_probe_absent) { probe(10, true, false); }

TEST(host_probe_empty_bus)
{
    Meatloaf m(PAL);
    bool present = true;
    CHECK(inHostMode([&](IECHost &host) { present = host.probeDevice(8); }, 1000 * MS));
    CHECK(!present);
}

/* ---- a computer that stops ---- */

/* Changes the lines step by step; only ATN and RESET are reported, as by VICE. */
struct Computer {
    uint64_t t = 20 * MS;
    bool jiffy = false;

    void set(uint8_t l)
    {
        uint8_t changed = bus->computer ^ l;
        mlTasksRunUntilNs(t);
        bus->computer = l;
        if (changed & (ATN | ML_LINE_RESET)) mlLinesChanged(t, l | bus->pulls);
    }
    void low(uint8_t l) { set(bus->computer | l); }
    void high(uint8_t l) { set(bus->computer & ~l); }
    void wait(uint64_t ns) { t += ns; mlTasksRunUntilNs(t); }

    /* How long Meatloaf takes, in us. */
    uint64_t until(uint8_t line, bool isLow)
    {
        for (uint64_t us = 0; us < 3000; us++) {
            if (!!(bus->pulls & line) == isLow) return us;
            wait(US);
        }
        return 9999;
    }

    /* Meatloaf holds DATA, and CLK is low. */
    void send(uint8_t byte, bool last = false)
    {
        high(CLK);
        ready = until(DATA, false);
        if (last) {
            CHECK(until(DATA, true) < 300);
            CHECK(until(DATA, false) < 100);
        }
        wait(50 * US);
        for (int i = 0; i < 8; i++, byte >>= 1) {
            low(CLK);
            if (i == 7 && jiffy) {      /* asks whether the device has JiffyDOS, too */
                high(DATA);
                CHECK(until(DATA, true) < 400);
                CHECK(until(DATA, false) < 400);
            }
            byte & 1 ? high(DATA) : low(DATA);
            wait(70 * US);
            high(CLK);
            wait(20 * US);
        }
        low(CLK);
        high(DATA);
        CHECK(until(DATA, true) < 1000);
        wait(100 * US);
    }
    uint64_t ready = 0;     /* of the last byte */

    void command(uint8_t first, uint8_t second, bool withJiffy = false)
    {
        low(ATN);
        CHECK(until(DATA, true) <= 4);
        wait(20 * US);
        low(CLK);
        wait(1000 * US);
        jiffy = withJiffy;
        send(first);
        jiffy = false;
        send(second);
    }
};

/* The worst neighbour: it never waits. */
static uint64_t *busyTask()
{
    static uint64_t ran;
    ran = 0;
    task("console", 5, [] { for (;;) { mlSpendNs(10 * US); ran += 10 * US; } });
    return &ran;
}

static void stuckAtn(uint8_t clk)
{
    Meatloaf m(PAL);
    mlDevicesStart(1 << 9, 0);
    uint64_t *ran = busyTask();
    Computer c;
    c.low(ATN);
    c.low(clk);
    /* A byte may be expected for 1 s, with interrupts off. */
    c.wait(1500 * MS);
    *ran = 0;
    c.wait(500 * MS);
    CHECK(*ran > 300 * MS);
    CHECK(!mlTasksOff());
    /* Nothing is lost by it. */
    c.high(ATN | CLK);
    c.wait(5 * MS);
    EQUAL(0, bus->pulls);
    c.command(0x29, 0x6F);
    c.high(ATN);
    c.wait(1 * MS);
    EQUAL(DATA, bus->pulls);
}

TEST(reset_closes_the_file)
{
    /* The file is open, and then not. */
    for (bool reset : { false, true }) {
        Meatloaf m(PAL);
        mlDevicesStart(1 << 9, 0);
        Computer c;
        c.command(0x29, 0xF2);
        c.high(ATN);
        c.wait(100 * US);
        for (const char *name = "TEST"; *name; name++) c.send((uint8_t)*name, !name[1]);
        c.command(0x3F, 0x3F);
        c.high(ATN | CLK);
        c.wait(5 * MS);
        if (reset) {
            c.low(ML_LINE_RESET);
            c.wait(5 * MS);
            c.high(ML_LINE_RESET);
            c.wait(5 * MS);
        }
        c.command(0x49, 0x62);
        c.low(DATA);
        c.high(ATN | CLK);
        CHECK(c.until(CLK, true) < 100);
        CHECK(c.until(CLK, false) < 1000);
        c.high(DATA);
        /* With nothing to send it leaves CLK alone. */
        EQUAL(!reset, c.until(CLK, true) < 200);
    }
}

TEST(stuck_atn) { stuckAtn(0); }
TEST(stuck_atn_and_clk) { stuckAtn(CLK); }

TEST(stuck_reset)
{
    Meatloaf m(PAL);
    mlDevicesStart(1 << 9, 0);
    uint64_t *ran = busyTask();
    Computer c;
    c.low(ML_LINE_RESET);
    c.wait(100 * MS);
    *ran = 0;
    c.wait(500 * MS);
    CHECK(*ran > 300 * MS);
    c.high(ML_LINE_RESET);
    c.wait(5 * MS);
    c.command(0x29, 0x6F);
}

TEST(stuck_listener)
{
    Meatloaf m(PAL);
    mlDevicesStart(1 << 9, 0);
    uint64_t *ran = busyTask();
    Computer c;
    c.command(0x29, 0x6F);
    c.high(ATN);
    c.wait(100 * MS);
    *ran = 0;
    c.wait(500 * MS);
    CHECK(*ran > 300 * MS);
    /* When the computer goes on, the byte arrives as ever. */
    c.send('I');
    CHECK(c.ready <= 5);
    c.command(0x3F, 0x3F);
}

TEST(stuck_talker)
{
    Meatloaf m(PAL);
    mlDevicesStart(1 << 9, 0);
    uint64_t *ran = busyTask();
    Computer c;
    c.command(0x49, 0x6F);
    c.low(DATA);
    c.high(ATN | CLK);
    CHECK(c.until(CLK, true) < 100);
    CHECK(c.until(CLK, false) < 1000);
    c.wait(100 * MS);
    *ran = 0;
    c.wait(500 * MS);
    CHECK(*ran > 300 * MS);
    /* 200 us without CLK would be the end of the text to the computer. */
    c.high(DATA);
    CHECK(c.until(CLK, true) <= 5);
}

TEST(stuck_listener_with_jiffydos)
{
    Meatloaf m(PAL);
    mlDevicesStart(1 << 9, 0);
    uint64_t *ran = busyTask();
    Computer c;
    c.command(0x29, 0x6F, true);
    c.high(ATN);
    CHECK(c.until(DATA, false) < 1000);
    /* Longer than the 500 ms after which a board feeds its watchdog. */
    c.wait(700 * MS);
    *ran = 0;
    c.wait(500 * MS);
    CHECK(*ran > 300 * MS);
    c.high(CLK);
    c.wait(500 * US);
    c.command(0x3F, 0x3F);
}

TEST(stuck_talker_with_jiffydos)
{
    Meatloaf m(PAL);
    mlDevicesStart(1 << 9, 0);
    uint64_t *ran = busyTask();
    Computer c;
    c.command(0x49, 0x6F, true);
    c.low(DATA);
    c.high(ATN | CLK);
    CHECK(c.until(CLK, true) < 100);
    CHECK(c.until(CLK, false) < 1000);
    c.wait(700 * MS);
    *ran = 0;
    c.wait(500 * MS);
    CHECK(*ran > 300 * MS);
    /* The first byte starts at once. */
    size_t sent = bus->sent.size();
    uint64_t cycle = mlNsToCycle(c.t);
    c.high(DATA);
    c.wait(100 * US);
    CHECK(bus->sent.size() > sent && bus->sent[sent].first - cycle < 20);
}

/* ---- SRQ from a lower task while the bus task waits ---- */

enum class Waits { Idle, Listener, JiffyListener, AtnLow };

/* Sends $55, then a single pulse, 100 ms after the last change of a line. */
static void srq(Waits waits)
{
    Meatloaf m(PAL);
    mlDevicesStart(1 << 9, 0);
    Computer c;
    if (waits == Waits::AtnLow) {
        c.low(ATN);
        c.wait(1500 * MS);      /* as in stuckAtn() */
    } else if (waits != Waits::Idle) {
        c.command(0x29, 0x6F, waits == Waits::JiffyListener);
        c.high(ATN);
    }
    c.wait(100 * MS);

    bool ok = false;
    uint64_t took = 0, pulseFrom = 0;
    task("console", 5, [&] {
        uint64_t t = mlNowNs();
        ok = IEC.sendSRQByte(0x55);
        took = mlNowNs() - t;
        vTaskDelay(5);
        pulseFrom = mlNsToCycle(mlNowNs());
        IEC.sendSRQ();
    });
    size_t before = bus->sent.size();
    /* In short runs, as VICE does it while mlPrecise() is on. */
    for (int us = 0; us < 300000; us++) c.wait(US);
    CHECK(ok);
    CHECK(took > 3 * MS && took < 4 * MS);
    CHECK(!mlTasksOff());

    /* Of each pulse: when it falls, and for how long. In cycles, about 1 us. */
    std::vector<std::pair<uint64_t, uint64_t>> pulses;
    bool low = false;
    for (size_t i = before; i < bus->sent.size(); i++) {
        bool now = bus->sent[i].second & ML_LINE_SRQ;
        if (now && !low) pulses.push_back({ bus->sent[i].first, 0 });
        if (!now && low) pulses.back().second = bus->sent[i].first - pulses.back().first;
        low = now;
    }
    CHECK(!low);
    CHECK(!pulses.empty() && pulses.back().first - pulseFrom <= 2);
    CHECK(!pulses.empty() && pulses.back().second >= 1 && pulses.back().second <= 2);
    EQUAL(10, pulses.size());
    if (pulses.size() != 10) return;
    for (int i = 0; i < 9; i++) {
        CHECK(pulses[i].second >= 7 && pulses[i].second <= 9);
        if (i == 0) continue;
        uint64_t gap = pulses[i].first - pulses[i - 1].first;
        uint64_t wanted = 0x55 >> (i - 1) & 1 ? 394 : 197;     /* 400 us, 200 us */
        CHECK(gap >= wanted - 2 && gap <= wanted + 2);
    }
}

TEST(srq_when_idle) { srq(Waits::Idle); }
TEST(srq_with_a_listener) { srq(Waits::Listener); }
TEST(srq_with_a_jiffydos_listener) { srq(Waits::JiffyListener); }
TEST(srq_with_atn_low) { srq(Waits::AtnLow); }

/* ---- delay ---- */

TEST(delay_lets_others_run)
{
    Meatloaf m(PAL);
    uint64_t atEnd = 0, offEnd = 0;
    bool ran = false, ranWhenOff = true;
    task("bus", 17, [&] {
        uint64_t t = mlNowNs();
        delay(3);
        atEnd = mlNowNs() - t;
        ran = bus->computer != 0;
        bus->computer = 0;
        mlInterrupts(false);
        t = mlNowNs();
        delay(3);
        offEnd = mlNowNs() - t;
        ranWhenOff = bus->computer != 0;
        mlInterrupts(true);
    });
    task("other", 5, [] { for (;;) { bus->computer = CLK; mlSpendNs(US); } });
    mlTasksRunUntilNs(50 * MS);
    EQUAL(3 * MS, atEnd);
    EQUAL(3 * MS, offEnd);
    CHECK(ran && !ranWhenOff);
}
