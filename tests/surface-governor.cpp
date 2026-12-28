// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++17 -Ipackage/yoga-usb tests/surface-governor.cpp
// SurfaceGovernor.h against a model of the power controller: its table put in order and capped where the firmware had the clock, the
// policy (up at once, down slowly, the busiest core, a person, hot, too hot, a sleeping core), and how a level is asked for (the fast
// channel, a controller that does not follow it, one that does not answer).
#include "SurfaceGovernor.h"
#include <cassert>
#include <cstdio>
#include <vector>
using namespace surfaceGovernor;

static const uint32_t kMhz[16] = {355, 883, 1132, 1382, 1593, 1785, 1996, 2188, 2400, 2611, 2822, 3033, 3225, 3436, 3628, 3801};

struct Chip { uint32_t has = 13, fastWrites = 0, messages = 0, waited = 0; bool deafFast = false, noFast = false, dead = false, deafAll = false; };
static bool fast(void *c, uint32_t n) { Chip &k = *static_cast<Chip *>(c); if (k.noFast) return false; ++k.fastWrites; if (!k.deafFast && !k.deafAll) k.has = n; return true; }
static int message(void *c, uint32_t n) { Chip &k = *static_cast<Chip *>(c); ++k.messages; if (k.dead) return -101; if (!k.deafAll) k.has = n; return 0; }
static int nowAt(void *c, uint32_t *n) { Chip &k = *static_cast<Chip *>(c); if (k.dead) return -101; *n = k.has; return 0; }
static void nap(void *c, uint32_t ms) { static_cast<Chip *>(c)->waited += ms; }

int main()
{
    uint32_t name[32], mhz[32];
    for (uint32_t n = 0; n < 16; ++n) { name[n] = n; mhz[n] = kMhz[n]; }
    Table t;
    // This machine: 16 levels up to 3801 MHz, the clock left at 3900: the ceiling is the table's top. Names begin at 0.
    assert(fromController(name, mhz, 16, 3900, t) == 0 && t.count == 16 && t.ceiling == 16 && t.name[16] == 15 && t.name[1] == 0);
    assert(t.floor == 3 && t.mhz[t.middle] * 10 >= 3801 * 6 && t.mhz[t.middle - 1] * 10 < 3801 * 6);
    // The clock left at 3225 (level 13 if that is what the controller's word meant): nothing above it. 2 % is within the measurement.
    assert(fromController(name, mhz, 16, 3225, t) == 0 && t.ceiling == 13 && t.name[13] == 12);
    assert(fromController(name, mhz, 16, 3165, t) == 0 && t.ceiling == 13);
    assert(fromController(name, mhz, 16, 3150, t) == 0 && t.ceiling == 12);
    // Not in order, an entry without a frequency, names that are no positions.
    { const uint32_t n2[5] = {40, 10, 30, 20, 50}, m2[5] = {3800, 0, 900, 2400, 4400};
      assert(fromController(n2, m2, 5, 3900, t) == 0 && t.count == 4 && t.ceiling == 3 && t.name[1] == 30 && t.name[2] == 20 && t.name[3] == 40 && t.name[4] == 50 && t.floor == 2); }
    // Too little to govern with: no table, no levels in reach.
    assert(fromController(name, mhz, 0, 3900, t) == -1 && !t.ceiling);
    assert(fromController(name, mhz, 16, 900, t) == -1 && !t.ceiling && fromController(name, mhz, 16, 0, t) == -1);
    for (uint32_t n = 0; n < 32; ++n) { name[n] = n; mhz[n] = 400 + 130 * n; }
    assert(fromController(name, mhz, 32, 3900, t) == 0 && t.count == 32 && t.mhz[t.ceiling] <= 3978 && t.mhz[t.ceiling + 1] > 3978);

    for (uint32_t n = 0; n < 16; ++n) { name[n] = n; mhz[n] = kMhz[n]; }
    assert(fromController(name, mhz, 16, 3900, t) == 0);
    const uint32_t top = t.ceiling;
    State s = {};
    uint32_t busy[6] = {0, 0, 0, 0, 0, 0};
    assert(step(s, t, busy, 6, false, 0) == top);            // begins where it is; idle: nothing yet
    for (unsigned n = 0; n < 3; ++n) assert(step(s, t, busy, 6, false, 0) == top);
    assert(step(s, t, busy, 6, false, 0) == t.floor + 1);    // the fifth window in a row: down, to one above the most wanted
    for (unsigned n = 0; n < 20; ++n) (void)step(s, t, busy, 6, false, 0);
    assert(s.level == t.floor + 1);                          // one above the floor is no two levels: it stays
    busy[3] = 1000;                                          // one core busy, five idle
    assert(step(s, t, busy, 6, false, 0) == top && s.demand == 500);            // a window without an idle moment: the ceiling at once
    busy[3] = 500;                                           // half busy
    assert(step(s, t, busy, 6, false, 0) == top);
    busy[3] = 300;                                           // light work: stays for half a second, then to what it needs and one more
    uint32_t level = top;
    for (unsigned n = 0; n < 30; ++n) { const uint32_t now = step(s, t, busy, 6, false, 0); assert(now <= level); level = now; }
    assert(level < 12 && level >= t.floor);
    { const uint32_t was = level; for (unsigned n = 0; n < 30; ++n) assert(step(s, t, busy, 6, false, 0) == was); }   // it settles
    busy[3] = 0;
    for (unsigned n = 0; n < 12; ++n) (void)step(s, t, busy, 6, false, 0);
    assert(s.level <= t.floor + 1);
    assert(step(s, t, busy, 6, true, 0) == t.middle);        // a person: the middle at once
    for (unsigned n = 0; n < 8; ++n) assert(step(s, t, busy, 6, true, 0) == t.middle);
    busy[0] = 800;                                           // busy, not full: the ceiling once the average says so
    assert(step(s, t, busy, 6, false, 0) < top);
    (void)step(s, t, busy, 6, false, 0);
    assert(step(s, t, busy, 6, false, 0) == top && s.demand >= 700);
    assert(step(s, t, busy, 6, false, 1) == t.middle);       // hot: the middle at once and no higher, however busy
    assert(step(s, t, busy, 6, true, 1) == t.middle);
    assert(step(s, t, busy, 6, true, 2) == t.floor);         // too hot: the floor, a person or not
    assert(step(s, t, busy, 6, false, 2) == t.floor);
    assert(step(s, t, busy, 6, false, 1) == t.middle);       // and back
    assert(step(s, t, busy, 6, false, 0) == top);
    busy[0] = 5000;                                          // the core gives no reading: its last value stays
    assert(step(s, t, busy, 6, false, 0) == top && s.average[0] > 700);
    s.level = 30;                                            // a level outside the table is never kept
    busy[0] = 0;
    assert(step(s, t, busy, 6, false, 0) <= top);

    // Heat: hot from 90 degrees to below 80, too hot from 100 to below 90; no sensor counts as hot.
    assert(heat(0, 296) == 0 && heat(0, 899) == 0 && heat(0, 900) == 1 && heat(1, 850) == 1 && heat(1, 799) == 0);
    assert(heat(1, 1000) == 2 && heat(2, 950) == 2 && heat(2, 899) == 1 && heat(2, 700) == 0 && heat(0, 0) == 1 && heat(2, 0) == 2);

    // Asking: the fast channel alone, looked at only when told to.
    Chip c;
    const Io io = {&c, fast, message, nowAt, nap};
    Way w = {};
    assert(ask(io, w, 3, false) == 0 && c.has == 3 && !c.messages && !c.waited);
    assert(ask(io, w, 9, true) == 0 && c.has == 9 && c.fastWrites == 2 && !c.messages && !w.messages);
    // A controller that does not follow it: the second time by message, and messages from then on.
    c.deafFast = true;
    assert(ask(io, w, 4, true) == -1 && c.has == 9 && !w.messages);
    assert(ask(io, w, 4, true) == 0 && c.has == 4 && w.messages && w.unlike == 2 && c.messages == 1);
    { const uint32_t writes = c.fastWrites; assert(ask(io, w, 5, false) == 0 && c.has == 5 && c.fastWrites == writes && c.messages == 2); }
    // It follows neither; it does not answer; there is no fast channel.
    c.deafAll = true;
    assert(ask(io, w, 6, true) == -1 && c.has == 5);
    c.dead = true;
    assert(ask(io, w, 6, true) == -2 && w.failed == 1);
    Chip d; d.noFast = true;
    const Io other = {&d, fast, message, nowAt, nap};
    w = {};
    assert(ask(other, w, 7, true) == 0 && d.has == 7 && w.messages && !d.fastWrites);
    puts("PASS: governor: the controller's table in order and capped at the firmware's clock; up at once, down slowly, a person, hot, too hot; the fast channel, then messages");
    return 0;
}
