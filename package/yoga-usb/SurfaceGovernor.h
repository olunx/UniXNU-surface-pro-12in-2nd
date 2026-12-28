// SPDX-License-Identifier: BSD-2-Clause-Patent
// The processor's speed following what is asked of it (surface-perf=6 in SurfacePerf.cpp). The part without hardware.
//
// Until now the cores ran all the time where the firmware left them (3900 MHz measured), busy or not. The speed is asked of the power
// controller as a level, and the controller names its levels and their MHz itself (build 8367275, boot 45: one domain for all six
// cores, 16 levels, top 3801 MHz).
//
// fromController(): the controller's table in order of speed, numbered from 1 here; the ceiling is the level the controller
// says it has as the governor begins, which is where the firmware left it, and nothing above it is ever asked for.
// (Until build bbe8316 it was the fastest level whose MHz were within the clock measured at that moment. The controller's MHz are not the
// clock's: on the device every level runs 1.134 times what the table says (boot 46: 355 is 402, 1382 is 1567, 2400 is 2721,
// 3801 is 4311), and the 3900 MHz the firmware leaves are its level 13, 3436 MHz by the table. So the two levels above that
// were taken for allowed and the cores ran at up to 4311 MHz. Nothing went wrong, and it was not what was meant.)
//
// step(): every tenth of a second, from how busy each core was. After Snapintosh's policy (compat/cpu-dvfs.h, MIT): the busiest core
// counts (one busy core keeps the shared cluster fast), averaged with the window before; seven tenths busy, or a window without an
// idle moment, asks for the ceiling, less for the lowest level that is a quarter faster than what is in use; up at once, down only
// after half a second of wanting at least two levels less, and then to one above the most that was wanted; a key, a touch or the pad
// keeps it at a middle level for a moment so that the first frame after a pause is not slow. Hot: at most the middle level; too hot:
// the floor.
//
// ask(): one level asked for. By the fast channel (one write, no answer), with the controller asked now and then what level it has;
// if that is another one twice, by messages from then on, as the OnePlus Pad 3 Pro port does (zhangxucheng018/UniXNU-iceland,
// IcelandCpuFreqProbe.cpp, BSD-2-Clause-Patent).
// tests/surface-governor.cpp
#pragma once
#include <stdint.h>

namespace surfaceGovernor {
constexpr unsigned kLevels = 33, kCores = 8;
constexpr uint32_t kFloorMhz = 1000, kBusyTop = 700, kBusyFull = 900, kDownWindows = 5;

struct Table {
    uint32_t mhz[kLevels];                                  // by this file's number, 1 the slowest; 0: there is none
    uint32_t name[kLevels];                                 // what the controller calls it
    uint32_t count, floor, ceiling, middle;                 // numbers; middle: the first with six tenths of the ceiling's speed
};

// has: the level the controller says it is at. 0: the table is filled. -1: that level is not in the table, or fewer than three are up to it.
inline int fromController(const uint32_t *name, const uint32_t *mhz, uint32_t count, uint32_t has, Table &t)
{
    t = {};
    for (uint32_t n = 0; n < count && t.count + 1 < kLevels; ++n) {
        if (!mhz[n]) continue;
        uint32_t at = ++t.count;
        for (; at > 1 && t.mhz[at - 1] > mhz[n]; --at) { t.mhz[at] = t.mhz[at - 1]; t.name[at] = t.name[at - 1]; }
        t.mhz[at] = mhz[n];
        t.name[at] = name[n];
    }
    for (uint32_t n = 1; n <= t.count; ++n) if (t.name[n] == has) t.ceiling = n;
    if (t.ceiling < 3) { t.ceiling = 0; return -1; }
    t.floor = 1;
    while (t.floor < t.ceiling && t.mhz[t.floor] < kFloorMhz) ++t.floor;
    t.middle = t.floor;
    while (t.middle < t.ceiling && t.mhz[t.middle] * 10 < t.mhz[t.ceiling] * 6) ++t.middle;
    return 0;
}

struct State {
    uint32_t level;                                         // asked for at present
    uint32_t average[kCores];                               // each core's busy share, thousandths, with the window before
    uint32_t lower, lowerMost;                              // windows in a row that wanted two levels less; the most they wanted
    uint32_t demand;                                        // the last window's, for the log
};

// 0 cool, 1 hot, 2 too hot, from the hottest sensor in tenths of a degree (0: none can be read, taken for hot). Back only ten degrees lower.
inline unsigned heat(unsigned was, uint32_t tenths)
{
    if (!tenths) return was > 1 ? was : 1;
    if (tenths >= 1000) return 2;
    if (was == 2 && tenths >= 900) return 2;
    if (tenths >= 900) return 1;
    return was && tenths >= 800 ? 1 : 0;
}

// busy[i]: thousandths of the window core i was not idle; above 1000: the core gave no reading (asleep), and keeps its last value.
inline uint32_t step(State &s, const Table &t, const uint32_t *busy, unsigned cores, bool person, unsigned hot)
{
    uint32_t demand = 0;
    bool full = false;                                      // a core that had no idle moment in this window: no averaging
    for (unsigned i = 0; i < cores && i < kCores; ++i) {
        if (busy[i] <= 1000) s.average[i] = (s.average[i] + busy[i] + 1) / 2;
        full = full || (busy[i] <= 1000 && busy[i] >= kBusyFull);
        if (s.average[i] > demand) demand = s.average[i];
    }
    s.demand = demand;
    const uint32_t top = hot > 1 ? t.floor : hot ? t.middle : t.ceiling;
    if (s.level < t.floor || s.level > t.ceiling) s.level = t.ceiling;
    uint32_t target = t.floor;
    if (demand >= kBusyTop || full) target = top;
    else {
        const uint64_t want = uint64_t(t.mhz[s.level]) * demand * 125 / 100000;
        while (target < top && t.mhz[target] < want) ++target;
        if (person && target < t.middle) target = t.middle < top ? t.middle : top;
    }
    if (target > s.level || s.level > top) {
        s.level = target > top || s.level > top ? top : target;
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

struct Io {
    void *ctx;
    bool (*fast)(void *ctx, uint32_t name);                 // the fast channel; false: there is none
    int (*message)(void *ctx, uint32_t name);               // 0: answered
    int (*now)(void *ctx, uint32_t *name);                  // 0: what the controller says it has
    void (*wait_ms)(void *ctx, uint32_t ms);
};
struct Way { bool messages; uint32_t unlike, failed; };     // messages: the fast channel is no longer used

// The level `name` asked for; with `check` the controller is asked what it has. 0: as asked (or not checked). -1: it has another one.
// -2: the controller does not answer.
inline int ask(const Io &io, Way &w, uint32_t name, bool check)
{
    if (!w.messages && !io.fast(io.ctx, name)) w.messages = true;
    if (w.messages && io.message(io.ctx, name)) { ++w.failed; return -2; }
    if (!check) return 0;
    uint32_t has = 0;
    for (unsigned turn = 0; turn < 2; ++turn) {
        io.wait_ms(io.ctx, 5);
        if (io.now(io.ctx, &has)) { ++w.failed; return -2; }
        if (has == name) return 0;
    }
    ++w.unlike;
    if (w.messages) return -1;
    if (w.unlike < 2) return -1;
    w.messages = true;                                      // twice: by message, and looked at once more
    if (io.message(io.ctx, name)) { ++w.failed; return -2; }
    io.wait_ms(io.ctx, 5);
    if (io.now(io.ctx, &has)) { ++w.failed; return -2; }
    return has == name ? 0 : -1;
}
}  // namespace surfaceGovernor
