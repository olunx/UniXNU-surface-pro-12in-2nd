// SPDX-License-Identifier: BSD-2-Clause-Patent
// The processor's speed following what is asked of it (branch optim, 2026-12-24; surface-perf=3 in SurfacePerf.cpp).
//
// Until now the cores ran all the time where the firmware left them (3900 MHz measured, round 38), busy or not. On this chip
// generation the speed is asked of the power firmware as a level number, and for the big cores only the cluster's own fast channel
// is followed (Snapintosh, compat/cpu-dvfs.h and docs/A16-CPU-CLOCKS-20261018.md, MIT: found on an X2 Elite laptop; the message
// route that SurfacePerf.cpp tried first was not even free here). This file is the part without hardware:
//
// learn(): which level is how fast. This machine's table is not known (the X2 Plus has other cores than the laptop measured there),
// and it cannot be asked for (the message route). So each level from 1 upwards is asked for once and the clock measured, until the
// speed the firmware had left is reached: that level is the ceiling, and nothing above it is ever asked for. If the clock does not
// follow the first levels, nothing more is written and there is no governor.
//
// step(): every tenth of a second, from how busy each core was. After Snapintosh's policy: the busiest core counts (one busy core
// keeps the shared cluster fast), averaged with the window before; seven tenths busy, or a window without an idle moment, asks for
// the ceiling, less for the lowest level
// that is a quarter faster than what is in use; up at once, down only after half a second of wanting at least two levels less, and
// then to one above the most that was wanted; a key, a touch or the pad keeps it at a middle level for a moment so that the first
// frame after a pause is not slow; too hot: the floor.
// tests/surface-governor.cpp
#pragma once
#include <stdint.h>

namespace surfaceGovernor {
constexpr unsigned kLevels = 32, kCores = 8;
constexpr uint32_t kFloorMhz = 1000, kBusyTop = 700, kBusyFull = 900, kDownWindows = 5;

struct Table {
    uint32_t mhz[kLevels];                                  // measured; 0: not asked for
    uint32_t floor, ceiling, middle;                        // level numbers; middle: the first with six tenths of the ceiling's speed
};
struct Io {
    void *ctx;
    void (*set)(void *ctx, uint32_t level);
    uint32_t (*mhz)(void *ctx);                             // the clock now, measured
    void (*wait_ms)(void *ctx, uint32_t ms);
};

// 0: the table is filled and the ceiling asked for again. -1: the clock does not follow (three levels asked, no slower): nothing
// more was written. -2: it followed and then made no sense (faster with a lower level); the fastest level seen that is no faster
// than `boot` was asked for, and there is no governor.
inline int learn(const Io &io, uint32_t boot, Table &t)
{
    t = {};
    uint32_t last = 0, flat = 0;
    bool followed = false;                                  // some level was clearly slower than where the firmware had it
    for (uint32_t level = 1; level < kLevels; ++level) {
        io.set(io.ctx, level);
        io.wait_ms(io.ctx, 30);
        const uint32_t now = io.mhz(io.ctx);
        t.mhz[level] = now;
        followed = followed || now * 10 <= boot * 9;
        if (!followed) {
            if (level < 3) continue;
            t = {};
            return -1;
        }
        if (level > 1 && now * 100 < last * 95) {           // slower than the level below
            uint32_t best = 1;
            for (uint32_t k = 1; k <= level; ++k) if (t.mhz[k] <= boot + boot / 50 && t.mhz[k] > t.mhz[best]) best = k;
            io.set(io.ctx, best);
            return -2;
        }
        flat = level > 1 && now * 100 < last * 102 ? flat + 1 : 0;
        if (now * 100 >= boot * 98 || flat >= 2) {          // where the firmware had it, or the firmware gives no more
            t.ceiling = flat >= 2 ? level - 2 : level;
            break;
        }
        last = now;
    }
    if (!t.ceiling) t.ceiling = kLevels - 1;
    for (uint32_t level = t.ceiling + 1; level < kLevels; ++level) t.mhz[level] = 0;
    t.floor = 1;
    while (t.floor < t.ceiling && t.mhz[t.floor] < kFloorMhz) ++t.floor;
    t.middle = t.floor;
    while (t.middle < t.ceiling && t.mhz[t.middle] * 10 < t.mhz[t.ceiling] * 6) ++t.middle;
    io.set(io.ctx, t.ceiling);
    return 0;
}

struct State {
    uint32_t level;                                         // asked for at present
    uint32_t average[kCores];                               // each core's busy share, thousandths, with the window before
    uint32_t lower, lowerMost;                              // windows in a row that wanted two levels less; the most they wanted
    uint32_t demand;                                        // the last window's, for the log
};

// busy[i]: thousandths of the window core i was not idle; above 1000: the core gave no reading (asleep), and keeps its last value.
inline uint32_t step(State &s, const Table &t, const uint32_t *busy, unsigned cores, bool person, bool hot)
{
    uint32_t demand = 0;
    bool full = false;                                      // a core that had no idle moment in this window: no averaging
    for (unsigned i = 0; i < cores && i < kCores; ++i) {
        if (busy[i] <= 1000) s.average[i] = (s.average[i] + busy[i] + 1) / 2;
        full = full || (busy[i] <= 1000 && busy[i] >= kBusyFull);
        if (s.average[i] > demand) demand = s.average[i];
    }
    s.demand = demand;
    if (s.level < t.floor || s.level > t.ceiling) s.level = t.ceiling;
    uint32_t target = t.floor;
    if (hot) target = t.floor;
    else if (demand >= kBusyTop || full) target = t.ceiling;
    else {
        const uint64_t want = uint64_t(t.mhz[s.level]) * demand * 125 / 100000;
        while (target < t.ceiling && t.mhz[target] < want) ++target;
        if (person && target < t.middle) target = t.middle;
    }
    if (target > s.level || hot) {
        s.level = target;
        s.lower = s.lowerMost = 0;
    } else if (target + 2 <= s.level) {
        if (target > s.lowerMost || !s.lower) s.lowerMost = s.lower && s.lowerMost > target ? s.lowerMost : target;
        if (++s.lower >= kDownWindows) {
            s.level = s.lowerMost + 1 < s.level ? s.lowerMost + 1 : s.level;
            s.lower = s.lowerMost = 0;
        }
    } else s.lower = s.lowerMost = 0;
    return s.level;
}
}  // namespace surfaceGovernor
