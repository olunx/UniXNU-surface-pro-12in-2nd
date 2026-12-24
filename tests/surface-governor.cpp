// SPDX-License-Identifier: BSD-2-Clause-Patent
// SurfaceGovernor.h against a model of the power firmware: learning the levels (to the speed it had left, with a cap, when it does
// not follow, when it makes no sense), and the policy (up at once, down slowly, the busiest core, a person, too hot, a sleeping core).
#include "SurfaceGovernor.h"
#include <cassert>
#include <cstdio>
#include <vector>
using namespace surfaceGovernor;

static const uint32_t kTable[23] = {0, 355, 883, 1132, 1382, 1593, 1785, 1996, 2188, 2400, 2611, 2822, 3033, 3225, 3436, 3628, 3801, 3955, 4128, 4281, 4454, 4800, 5011};
static uint32_t asked, cap = 22, deaf, crooked, waited;
static std::vector<uint32_t> writes;
static void set(void *, uint32_t level) { writes.push_back(level); if (!deaf) asked = level; }
static uint32_t mhz(void *)
{
    uint32_t level = asked > cap ? cap : asked;
    if (crooked && level == crooked) level = 2;
    return deaf ? 3955 : kTable[level < 23 ? level : 22] + (asked % 3);          // a little noise
}
static void wait(void *, uint32_t ms) { waited += ms; }
static const Io io = {nullptr, set, mhz, wait};

int main()
{
    Table t;
    asked = 17; writes.clear();                              // the firmware left it at level 17: 3955 MHz
    assert(learn(io, 3955, t) == 0 && t.ceiling == 17 && t.floor == 3 && t.mhz[1] / 10 == 35 && t.mhz[17] / 10 == 395 && !t.mhz[18] && asked == 17);
    assert(writes.size() == 18 && writes[0] == 1 && writes[16] == 17 && writes.back() == 17 && waited == 17 * 30);
    for (uint32_t w : writes) assert(w >= 1 && w <= 17);     // nothing above where it was
    assert(t.mhz[t.middle] * 10 >= t.mhz[17] * 6 && t.mhz[t.middle - 1] * 10 < t.mhz[17] * 6);

    cap = 12; writes.clear();                                // the firmware gives no more than level 12, below where it was measured
    assert(learn(io, 3955, t) == 0 && t.ceiling == 12 && !t.mhz[13] && writes.back() == 12 && writes.size() == 15);
    cap = 22;

    deaf = 1; writes.clear();                                // it does not follow: three levels, then nothing more
    assert(learn(io, 3955, t) == -1 && writes.size() == 3 && !t.ceiling);
    deaf = 0;

    crooked = 9; writes.clear();                             // level 9 is slower than 8: the fastest sensible one is asked for, no governor
    assert(learn(io, 3955, t) == -2 && writes.back() == 8 && asked == 8);
    crooked = 0;

    asked = 17;
    assert(learn(io, 3955, t) == 0);
    State s = {};
    uint32_t busy[6] = {0, 0, 0, 0, 0, 0};
    assert(step(s, t, busy, 6, false, false) == 17);         // begins where it is; idle: nothing yet
    for (unsigned n = 0; n < 3; ++n) assert(step(s, t, busy, 6, false, false) == 17);
    assert(step(s, t, busy, 6, false, false) == t.floor + 1 && s.level == 4);      // the fifth window in a row: down, to one above the most wanted
    for (unsigned n = 0; n < 20; ++n) (void)step(s, t, busy, 6, false, false);
    assert(s.level == 4);                                    // one above the floor is no two levels: it stays
    busy[3] = 1000;                                          // one core busy, five idle
    assert(step(s, t, busy, 6, false, false) == 17 && s.demand == 500);            // a window without an idle moment: the ceiling at once
    busy[3] = 500;                                           // half busy
    assert(step(s, t, busy, 6, false, false) == 17);
    busy[3] = 300;                                           // light work: stays for half a second, then to what it needs and one more
    uint32_t level = 17;
    for (unsigned n = 0; n < 30; ++n) { const uint32_t now = step(s, t, busy, 6, false, false); assert(now <= level); level = now; }
    assert(level < 12 && level >= t.floor && t.mhz[level] * 1000 >= t.mhz[level] * 300 * 125 / 100);
    {
        const uint32_t was = level;                          // it settles: no further changes
        for (unsigned n = 0; n < 30; ++n) assert(step(s, t, busy, 6, false, false) == was);
    }
    busy[3] = 0;
    for (unsigned n = 0; n < 12; ++n) (void)step(s, t, busy, 6, false, false);
    assert(s.level <= t.floor + 1);
    assert(step(s, t, busy, 6, true, false) == t.middle);    // a person: the middle at once
    for (unsigned n = 0; n < 8; ++n) assert(step(s, t, busy, 6, true, false) == t.middle);
    busy[0] = 800;                                           // busy, not full: the ceiling once the average says so
    assert(step(s, t, busy, 6, false, false) < 17);
    (void)step(s, t, busy, 6, false, false);
    assert(step(s, t, busy, 6, false, false) == 17 && s.demand >= 700);
    assert(step(s, t, busy, 6, false, true) == t.floor);     // too hot: the floor at once, whatever is asked
    assert(step(s, t, busy, 6, false, true) == t.floor);
    assert(step(s, t, busy, 6, false, false) == 17);         // and back
    busy[0] = 5000;                                          // the core gives no reading: its last value stays
    assert(step(s, t, busy, 6, false, false) == 17 && s.average[0] > 700);
    s.level = 30;                                            // a level outside the table is never kept
    busy[0] = 0;
    assert(step(s, t, busy, 6, false, false) <= 17);
    puts("PASS: governor: levels learnt up to where the firmware was, a cap, a firmware that does not follow, one that makes no sense; up at once, down slowly, a person, too hot");
    return 0;
}
