// SPDX-License-Identifier: BSD-2-Clause-Patent
// surface-perf=1: the processor's cores at the level their firmware calls sustained, instead of where the firmware left them. One step
// after the other until the measured clock rises: a message to the first controller, one to the cluster's own controller, the cluster's
// fast channel. The temperature sensors are read every two seconds; above 90 degrees the level goes back until they are under 80.
// surface-perf=2 only looks and measures.
// surface-perf=6: the speed follows the load; see "the speed follows the load" below. (3 was an earlier try at it and does nothing now.)
// surface-perf=5 (2026-12-28): the speed controller looked for where Linux has it for this very chip (kalambo.dtsi), not for the
// reference board; see "this chip's own places" below.
#include "SurfaceSwitch.h"
#include "surface_scmi.h"
#include "SurfaceGovernor.h"
#include "SurfacePerfLook.h"
#include <kern/clock.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <libkern/libkern.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" {
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t value, uint64_t *fault_esr);
void surface_perf_probe(void);
void surface_perf_report(void);
// For the governor (surface-perf=6), declared here and not in the file's private part: they are the kernel's and another file's.
struct processor;
extern struct processor *processor_array[];                 // osfmk/kern/processor.c, by core number; null where there is none
void processor_cpu_load_info(struct processor *processor, unsigned int ticks[4]);      // adds user, system, idle (and nothing for nice)
extern int surface_cpu_governor;                            // surface_optim_ctl.c
void surface_perf_person(void);
uint32_t surface_sleep_phase(void);                         // SurfaceSleep.cpp: 0 awake, 1 a sleep is announced, 2 back in the dark, 3 only the display is dark
}

extern "C" void surface_wifi_rest_set(unsigned on);                                     // SurfaceWifiStack.cpp
extern "C" unsigned surface_wifi_rest_count(void);
extern "C" unsigned armcpu_stats_row(unsigned index, char *row, unsigned size);     // UniXNU/ArmCpu: its statistics, one text row a call
extern "C" void surface_idle_set(unsigned mode);                                       // SurfaceIdle.cpp
extern "C" unsigned surface_idle_row(unsigned index, char *row, unsigned size);
extern "C" void surface_llcc_report(void);                                              // SurfaceLlcc.cpp
extern "C" int surface_tone_ask(int percent);                                           // SurfaceAudio.cpp: the test tone; 0 asked for
namespace {
struct Page {
    volatile uint32_t *base = nullptr;
    bool open(uint64_t physical, uint32_t bytes)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        base = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
        return base != nullptr;
    }
};
volatile bool gFault;
uint32_t readAt(const Page &p, uint32_t at)
{
    uint32_t v = 0;
    uint64_t esr = 0;
    if (!gFault && !yoga_safe_mmio_rd32(p.base + at / 4, &v, &esr)) gFault = true;
    return v;
}
void writeAt(const Page &p, uint32_t at, uint32_t v)
{
    uint64_t esr = 0;
    if (!gFault && !yoga_safe_mmio_wr32(p.base + at / 4, v, &esr)) gFault = true;
}

// Shared memory inside one page, and the doorbell of channel 0: command word of the controller's transmit block.
struct Link { Page shared, bell; uint32_t offset; };
constexpr uint64_t kShared = 0x81e08000;
constexpr uint64_t kBell[3] = {0x19980000, 0x1a980000, 0x1b980000};
Link gFirst, gOwn;
scmi_perf gPerf;
Page gSensors[8];
volatile int gState;
uint32_t gBefore, gNow, gHot, gThrottles, gLevel, gDomain, gOwnDomain, gLow;

scmi_channel channel(Link *link)
{
    scmi_channel c = {};
    c.ctx = link;
    c.rd = [](void *x, uint32_t at) { auto *l = static_cast<Link *>(x); return readAt(l->shared, l->offset + at); };
    c.wr = [](void *x, uint32_t at, uint32_t v) { auto *l = static_cast<Link *>(x); writeAt(l->shared, l->offset + at, v); };
    c.ring = [](void *x, uint32_t v) { __asm__ volatile("dsb sy" ::: "memory"); writeAt(static_cast<Link *>(x)->bell, 0x104, v); };
    c.wait_us = [](void *, uint32_t us) { IODelay(us); };
    return c;
}

// A chain of additions, each of which needs the one before: one a cycle. The best of several short runs, so that an interrupt does not count.
uint32_t megahertz()
{
    uint64_t best = ~0ull;
    for (unsigned run = 0; run < 60; ++run) {
        uint64_t x = run, n = 4000, t0 = 0, t1 = 0;
        __asm__ volatile("isb\n mrs %[t0], cntvct_el0\n 1:\n .rept 32\n add %[x], %[x], #1\n .endr\n subs %[n], %[n], #1\n b.ne 1b\n isb\n mrs %[t1], cntvct_el0\n"
                         : [x] "+r"(x), [n] "+r"(n), [t0] "=&r"(t0), [t1] "=&r"(t1) :: "cc");
        if (t1 - t0 < best && t1 != t0) best = t1 - t0;
        if (run % 10 == 9) IOSleep(1);
    }
    uint64_t hz = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    return best == ~0ull ? 0 : static_cast<uint32_t>(4000ull * 32ull * hz / best / 1000000ull);
}

// The hottest sensor, in tenths of a degree. TSENS v2: status word n at 0xa0 + 4n, bit 21 valid, bits 11:0 the temperature.
uint32_t hottest()
{
    int32_t top = -10000;
    for (const Page &p : gSensors) {
        if (!p.base) continue;
        for (uint32_t n = 0; n < 16 && !gFault; ++n) {
            const uint32_t v = readAt(p, 0xa0 + 4 * n);
            const int32_t t = static_cast<int32_t>(v << 20) >> 20;
            if (v >> 21 & 1u && t > top && t < 1500) top = t;
        }
    }
    return top < 0 ? 0 : static_cast<uint32_t>(top);
}

bool useful(const char *how, int result)
{
    IOSleep(20);
    gNow = megahertz();
    IOLog("Surface CPU: %s: result=%d, now %u MHz\n", how, result, gNow);
    return gNow > gBefore + gBefore / 50;
}

bool fastSet(uint32_t level)
{
    const scmi_fast &f = gPerf.domain[gDomain].fast;
    for (uint64_t block : kBell) {
        // Only inside a controller's own transmit block, and only its command words of the performance channels.
        if (f.level < block + 0x118 || f.level >= block + 0x148 || f.bell < block + 0x11c || f.bell >= block + 0x148 || (f.level | f.bell) & 3) continue;
        Page p;
        if (!p.open(block, 0x1000)) return false;
        writeAt(p, static_cast<uint32_t>(f.level - block), level);
        __asm__ volatile("dsb sy" ::: "memory");
        if (f.attributes & 1u) writeAt(p, static_cast<uint32_t>(f.bell - block), f.bell_set);
        return true;
    }
    return false;
}

int gWay;                                                   // which step worked: 1 first controller, 2 own controller, 3 fast channel
int setLevel(uint32_t level)
{
    if (gWay == 3) return fastSet(level) ? 0 : -1;
    scmi_channel c = channel(gWay == 2 ? &gOwn : &gFirst);
    return scmi_perf_set(&c, gWay == 2 ? gOwnDomain : gDomain, level);
}


// ---- surface-perf=6: the speed follows the load (2026-12-28; SurfaceGovernor.h) ------------------------------------------------------
// The way to the speed controller is the one the look perf:5 found (build 8367275, boot 45: it answers at this chip's own places). Its
// own table says which levels there are. First one step down and back, measured, as perf:5 makes it; only if the clock follows does the
// governor begin, else the level found is asked for again and nothing more is written. Levels go by the fast channel the controller
// names (0x1a980118, its bell 0x1a98011c), now and then checked against what the controller says it has, and by messages if that does
// not fit. Never above the level the firmware had left.
// Load: each core's idle time as the kernel keeps it (processor_cpu_load_info: hundredths of a second), every tenth of a second.
// sudo sysctl kern.surface_cpu_governor=0 (surface_optim_ctl.c): the ceiling, and left there, until set to 1 again.
// (Until 2026-12-28 a governor of the same kind stood here as perf:3; it wrote level numbers it had to learn by measuring to that same
// block and the clock did not follow (build cad920f). The numbers are now the controller's own.)
constexpr uint64_t kReceive = 0x17610000;
uint32_t gChanges, gWindows, gSpent[surfaceGovernor::kLevels];
surfaceGovernor::Table gTable;
surfaceGovernor::State gGovernor;
surfaceGovernor::Way gSetting;
volatile uint64_t gPersonAt;
uint64_t uptimeMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
// The fast channel of domain 0, through the page of the doorbell that is mapped already: only inside this chip's one transmit block,
// and only the words of its performance channels.
bool fastAsk(uint32_t name)
{
    const scmi_fast &f = gPerf.domain[0].fast;
    constexpr uint64_t block = 0x1a980000;
    if (f.level < block + 0x118 || f.level >= block + 0x148 || f.bell < block + 0x11c || f.bell >= block + 0x148 || (f.level | f.bell) & 3) return false;
    writeAt(gFirst.bell, static_cast<uint32_t>(f.level - block), name);
    __asm__ volatile("dsb sy" ::: "memory");
    if (f.attributes & 1u) writeAt(gFirst.bell, static_cast<uint32_t>(f.bell - block), f.bell_set);
    return !gFault;
}
void readBusy(uint32_t busy[surfaceGovernor::kCores])
{
    static uint32_t lastAll[surfaceGovernor::kCores], lastIdle[surfaceGovernor::kCores];
    for (unsigned i = 0; i < surfaceGovernor::kCores; ++i) {
        busy[i] = 2000;
        struct processor *core = processor_array[i];
        if (!core) continue;
        unsigned int ticks[4] = {};
        processor_cpu_load_info(core, ticks);
        const uint32_t all = ticks[0] + ticks[1] + ticks[2], spent = all - lastAll[i], idle = ticks[2] - lastIdle[i];
        lastAll[i] = all;
        lastIdle[i] = ticks[2];
        if (spent && spent < 1000) busy[i] = (spent - (idle < spent ? idle : spent)) * 1000 / spent;
    }
}
void govern(scmi_channel &c)
{
    using namespace surfaceGovernor;
    const scmi_domain &o = gPerf.domain[0];
    const uint32_t boot = megahertz();
    const uint32_t known = o.levels < SCMI_LEVELS ? o.levels : SCMI_LEVELS;
    if (fromController(o.level_index, o.level_mhz, known, o.level, gTable)) {
        gState = 2;
        IOLog("Surface CPU: governor: not started: the level the controller says it has (%u) is not among its %u levels, or fewer than three are up to it\n", o.level, o.levels);
        return;
    }
    const uint32_t lowest = gTable.name[1], top = gTable.name[gTable.ceiling];
    IOLog("Surface CPU: next: the lowest level (%u, %u MHz) for a tenth of a second, then level %u (%u MHz; the firmware left %u MHz and calls it level %u)\n", lowest, gTable.mhz[1], top,
          gTable.mhz[gTable.ceiling], boot, o.level);
    IOSleep(5000);
    const int down = scmi_perf_set(&c, 0, lowest);
    IOSleep(60);
    const uint32_t low = megahertz();
    const int up = scmi_perf_set(&c, 0, top);
    IOSleep(60);
    gNow = megahertz();
    uint32_t has = 0;
    const int answered = scmi_perf_get(&c, 0, &has);
    const bool follows = surfacePerf::followed(gTable.mhz[gTable.ceiling], low, gNow);
    IOLog("Surface CPU: governor: level %u asked (%d): %u MHz; level %u asked (%d): %u MHz; the controller says level %u (%d); the clock %s\n", lowest, down, low, top, up, gNow, has,
          answered, follows ? "follows" : "did not follow: the level found is asked for again, there is no governor");
    if (!follows || gFault) {
        (void)scmi_perf_set(&c, 0, o.level);
        gState = gFault ? -3 : -5;
        return;
    }
    const Io io = {&c, [](void *, uint32_t name) { return fastAsk(name); }, [](void *x, uint32_t name) { return scmi_perf_set(static_cast<scmi_channel *>(x), 0, name); },
                   [](void *x, uint32_t *name) { return scmi_perf_get(static_cast<scmi_channel *>(x), 0, name); }, [](void *, uint32_t ms) { IOSleep(ms); }};
    gWay = 1;
    gState = 1;
    gDomain = 0;
    gGovernor = {};
    gGovernor.level = gLevel = gTable.ceiling;
    IOLog("Surface CPU: governor: begins: floor %u MHz, middle %u MHz, ceiling %u MHz by the controller's table (level %u, the clock measured there %u MHz, as the firmware left it %u MHz)\n",
          gTable.mhz[gTable.floor], gTable.mhz[gTable.middle], gTable.mhz[gTable.ceiling], top, gNow, boot);
    enum { Load, Off, Asleep } held = Load;                 // why the level is held at the ceiling, if it is
    unsigned hot = 0;
    uint32_t busy[kCores];
    readBusy(busy);
    uint64_t told = uptimeMs();
    while (!gFault && gSetting.failed < 5) {
        IOSleep(100);
        const uint32_t phase = surface_sleep_phase();
        const auto now = (phase == 1 || phase == 2) ? Asleep : !surface_cpu_governor ? Off : Load;
        if (now != Load) {                                  // a sleep is under way, or it was switched off: the ceiling, once
            if (held != now) {
                if (held == Load) (void)ask(io, gSetting, gTable.name[gTable.ceiling], true);
                if (now == Off) IOLog("Surface CPU: governor: off, at the ceiling\n");
                gGovernor.level = gLevel = gTable.ceiling;
                held = now;
            }
            continue;
        }
        if (held != Load) {                                 // after a sleep the firmware may have a level of its own: asked for again
            if (held == Off) IOLog("Surface CPU: governor: on again\n");
            held = Load;
            readBusy(busy);
            gGovernor = {};
            gGovernor.level = gLevel = gTable.ceiling;
            (void)ask(io, gSetting, gTable.name[gTable.ceiling], true);
            continue;
        }
        readBusy(busy);
        bool check = false;
        if (++gWindows % 20 == 0) {                         // every two seconds: how hot, and has the controller still what was asked for
            gHot = hottest();
            const unsigned was = hot;
            hot = heat(hot, gHot);
            if (hot > was) ++gThrottles;
            check = true;
        }
        const uint64_t at = uptimeMs();
        const uint32_t was = gGovernor.level, level = step(gGovernor, gTable, busy, kCores, at - __atomic_load_n(&gPersonAt, __ATOMIC_RELAXED) < 300, hot);
        if (level != was || check) {
            const bool messages = gSetting.messages;
            const int r = ask(io, gSetting, gTable.name[level], check || gChanges < 10);
            if (level != was) ++gChanges;
            gLevel = level;
            if (gSetting.messages != messages) IOLog("Surface CPU: governor: the controller does not follow the fast channel: messages from here on\n");
            if (r && gSetting.unlike + gSetting.failed <= 6)
                IOLog("Surface CPU: governor: level %u asked for by %s: %s\n", gTable.name[level], gSetting.messages ? "message" : "the fast channel",
                      r == -2 ? "no answer" : "the controller has another one");
        }
        ++gSpent[level];
        if (at - told >= 60000) {
            told = at;
            uint32_t low60 = 0, middle60 = 0, top60 = 0;
            for (unsigned n = 1; n <= gTable.ceiling; ++n) { (n == gTable.ceiling ? top60 : n <= gTable.floor + 1 ? low60 : middle60) += gSpent[n]; gSpent[n] = 0; }
            gNow = megahertz();
            IOLog("Surface CPU: governor: level %u (%u MHz), %u MHz measured; the last minute's windows: at the floor %u, between %u, at the ceiling %u; %u changes in all; by %s, another level "
                  "than asked %u times, no answer %u times; busiest core %u/1000; hottest %u.%u C, held down for heat %u times\n", gTable.name[level], gTable.mhz[level], gNow, low60, middle60, top60,
                  gChanges, gSetting.messages ? "messages" : "the fast channel", gSetting.unlike, gSetting.failed, gGovernor.demand, gHot / 10, gHot % 10, gThrottles);
        }
    }
    if (!gFault) (void)fastAsk(gTable.name[gTable.ceiling]);
    gState = -3;
    IOLog("Surface CPU: governor: ended (fault %u, no answer %u times): the ceiling was asked for last\n", unsigned(gFault), gSetting.failed);
}

// ---- surface-perf=5: this chip's own places (2026-12-28, written without a device run between) ----------------------------------------
// Everything above took the speed controller's places from Linux's glymur.dtsi, the description of the reference board's chip. This
// machine's chip is the smaller one of the family, and mainline Linux has a description of its own for it: kalambo.dtsi (on top of
// mahua.dtsi and glymur.dtsi) takes the first six cores and their cluster out and changes three things for the speed controller:
//   the mailbox's transmit block   0x1a980000   (glymur: 0x19980000, the block of the cluster this chip does not have)
//   the shared section for sending 0x81e08800   (glymur: 0x81e08780; the section for hearing stays at 0x81e08600)
//   the cores' performance domain  0, for all six
// That fits what this machine did with the reference board's places: the section at 0x81e08780 held bytes that differ from start to
// start (it lies between this chip's two sections), and the machine restarted where 0x19980100 was to be read (build 7e8f5b8).
// The look, each step named in the log five seconds before it is made:
//   1  the section at 0x81e08800 is read, twice five seconds apart: plain memory, in the page read before without trouble;
//   2  only if it looks like a message channel that is free (state 1, flags 0 or 1, a length that fits): the speed controller is asked
//      what it has (the same messages as before, now through this section and the doorbell 0x1a980104; that block was written by the
//      governor of build cad920f without trouble, and is never read);
//   3  only if it answered: the lowest level it allows is asked for, the clock is measured, the level found is asked for again and
//      the clock measured once more. A tenth of a second at the lowest level; nothing stays changed.
// Nothing follows the load yet: that is the governor's work, once this look has shown the way to the controller.
// perf:6 does steps 1 and 2 and then goes on in govern() above.
constexpr uint64_t kOwnBell = 0x1a980000;
constexpr uint32_t kSend = 0x800, kHear = 0x600;            // in the page at kShared
void ownPlaces(bool follow)
{
    IOSleep(145000);                                        // after the start's other work, as the look perf:2 waits
    Page &m = gFirst.shared;
    if (!m.open(kShared, 0x1000) || !gFirst.bell.open(kOwnBell, 0x1000)) {
        gState = -2;
        IOLog("Surface CPU: this chip's places: the shared memory or the doorbell's block cannot be mapped\n");
        return;
    }
    gFirst.offset = kSend;
    IOLog("Surface CPU: next: reading the shared memory at this chip's own places (0x81e08800 for sending, 0x81e08600 for hearing; plain memory)\n");
    IOSleep(5000);
    IOLog("Surface CPU: this chip's places: sending: %x %x %x %x %x %x %x %x; hearing: %x %x %x %x %x %x %x %x (fault %u)\n", readAt(m, kSend), readAt(m, kSend + 4),
          readAt(m, kSend + 8), readAt(m, kSend + 12), readAt(m, kSend + 16), readAt(m, kSend + 20), readAt(m, kSend + 24), readAt(m, kSend + 28), readAt(m, kHear),
          readAt(m, kHear + 4), readAt(m, kHear + 8), readAt(m, kHear + 12), readAt(m, kHear + 16), readAt(m, kHear + 20), readAt(m, kHear + 24), readAt(m, kHear + 28),
          unsigned(gFault));
    IOSleep(5000);
    const uint32_t state = readAt(m, kSend + 4), flags = readAt(m, kSend + 16), length = readAt(m, kSend + 20);
    IOLog("Surface CPU: this chip's places: five seconds on: sending: %x %x %x %x %x %x (fault %u)\n", readAt(m, kSend), state, readAt(m, kSend + 8), readAt(m, kSend + 12), flags,
          length, unsigned(gFault));
    // NOTHING IS WRITTEN unless the section is a free message channel: state exactly 1, flags 0 or 1, a length inside the section.
    if (!surfacePerf::channelFree(state, flags, length) || gFault) {
        gState = -5;
        IOLog("Surface CPU: this chip's places: the section for sending is no free message channel (state %x, flags %x, length %x): nothing is written, no message is sent\n",
              state, flags, length);
        return;
    }
    IOLog("Surface CPU: next: the first message to the speed controller (section 0x81e08800, doorbell 0x1a980104)\n");
    IOSleep(5000);
    scmi_channel c = channel(&gFirst);
    const int asked = scmi_perf_query(&c, &gPerf);
    IOLog("Surface CPU: this chip's places: query=%d version=%x domains=%u failures=%u last=%d fault=%u\n", asked, gPerf.version, gPerf.count, c.failures, int(c.last),
          unsigned(gFault));
    for (uint32_t d = 0; d < gPerf.count && d < SCMI_DOMAINS; ++d) {
        const scmi_domain &o = gPerf.domain[d];
        IOLog("Surface CPU: domain %u \"%s\" flags=%x levels=%u top=%u MHz sustained=%u (%u MHz) limits=%u..%u level=%u fast=%llx/%llx %x %x\n", d, o.name, o.flags,
              o.levels, o.top_mhz, o.sustained_level, o.sustained_mhz, o.limit_low, o.limit_high, o.level, o.fast.level, o.fast.bell, o.fast.attributes, o.fast.bell_set);
    }
    if (asked || gFault || !gPerf.count) {
        gState = asked ? asked : gFault ? -3 : -5;
        return;
    }
    // All six cores are in domain 0 (kalambo.dtsi). The lowest level the controller allows, for a tenth of a second, and back.
    const scmi_domain &o = gPerf.domain[0];
    {
        char table[SCMI_LEVELS * 12 + 1] = "";
        size_t used = 0;
        for (uint32_t n = 0; n < o.levels && n < SCMI_LEVELS && used < sizeof(table); ++n)
            used += static_cast<size_t>(snprintf(table + used, sizeof(table) - used, " %u:%u", o.level_index[n], o.level_mhz[n]));
        IOLog("Surface CPU: this chip's places: levels (what is asked for:MHz):%s\n", table);
        IOLog("Surface CPU: this chip's places: the levels' own numbers %u..%u, %u left unread\n", o.level_value[0], o.level_value[(o.levels && o.levels <= SCMI_LEVELS ? o.levels : 1) - 1], o.left);
    }
    if (follow) {
        govern(c);
        return;
    }
    // Build 8367275, boot 45: the controller answered and named no limits (0..0) at level 13 of 16. The table then says where to.
    uint32_t back = surfacePerf::levelBack(o.level, o.limit_low, o.limit_high), lowest = o.limit_low;
    if (!back) {
        const surfacePerf::Step s = surfacePerf::stepFromTable(o.level_index, o.level_mhz, o.levels < SCMI_LEVELS ? o.levels : SCMI_LEVELS, o.level);
        back = s.back;
        lowest = s.low;
        if (back) IOLog("Surface CPU: this chip's places: no limits named (%u..%u); from the table: level %u is %u MHz, the lowest is level %u with %u MHz\n",
                        o.limit_low, o.limit_high, s.back, s.backMhz, s.low, s.lowMhz);
    }
    if (!back) {
        gState = 2;
        IOLog("Surface CPU: this chip's places: the controller answers; it names no level to go back to (level %u, limits %u..%u, not in the table above its lowest), so none is asked for\n",
              o.level, o.limit_low, o.limit_high);
        return;
    }
    IOLog("Surface CPU: next: the lowest level (%u) for a tenth of a second, then level %u again\n", lowest, back);
    IOSleep(5000);
    const uint32_t before = megahertz();
    const int down = scmi_perf_set(&c, 0, lowest);
    IOSleep(60);
    const uint32_t low = megahertz();
    const int up = scmi_perf_set(&c, 0, back);
    IOSleep(60);
    gNow = megahertz();
    uint32_t level = 0;
    const int answered = scmi_perf_get(&c, 0, &level);
    gDomain = 0;
    gLevel = back;
    gWay = surfacePerf::followed(before, low, gNow) ? 1 : 0;
    gState = 2;
    IOLog("Surface CPU: this chip's places: %u MHz before; level %u asked (%d): %u MHz; level %u asked (%d): %u MHz; the controller says level %u now (%d); the clock %s\n",
          before, lowest, down, low, back, up, gNow, level, answered, gWay ? "follows the messages: this is the way to the speed controller" : "did not follow");
}

void body(void *, wait_result_t)
{
    const unsigned wanted = surfaceSwitch("perf");
    IOSleep(3000);
    gBefore = megahertz();
    for (unsigned n = 0; n < 8; ++n) (void)gSensors[n].open(0x0c22c000 + 0x1000 * n, 0x1000);
    gHot = hottest();
    IOLog("Surface CPU: %u MHz as the firmware left it, hottest %u.%u C\n", gBefore, gHot / 10, gHot % 10);
    if (wanted == 4) {
        // How the cores idle, and what the firmware offers for powering an idle core down: the framework's CPU driver keeps the figures (with
        // boot-arg diag=1 also for each core: how long the idle periods are and what ends them) and asks the firmware once (PSCI version,
        // CPU_SUSPEND, the suspend mode; calls that change nothing). They are only read here, twice, after the start's own work.
        // Build 3773fda on the device: the firmware offers powering a core down (PSCI 1.1, CPU_SUSPEND with both of its modes), and in
        // the start's first two minutes a core was woken thousands of times a second (core 0: 890,000 idle periods, all but 169 under
        // 8 ms), so nearly no idle period is long enough for it. The second reading was not reached. Now four readings a minute apart,
        // so that three minutes at rest can be told from the start's own work; in the third of them this port's Wi-Fi thread rests
        // longer when it has nothing to do (surface_wifi_rest), to see what its look every millisecond costs. It stays so afterwards.
        // 2026-12-27 (written without a device run between): two readings more, for the idle cores' retention state (SurfaceIdle.cpp).
        // After the fourth reading the cores other than the boot core take it, after the fifth the boot core too; it stays so afterwards.
        // Each step's reading is the one a minute after it, so one start shows the machine as it was, with the Wi-Fi thread at rest,
        // and with each of the two modes: six readings, seven minutes.
        // Later that day: boots 30 and 33 got two readings and one. Not because the owner left early, as was first written here: left
        // alone on battery, macOS went to sleep by itself 213 s and 157 s after the start and slept until he came back (274 s and
        // 424 s; this log's clock does not count a sleep). So the entry's start-up job now holds idle sleep off for five minutes
        // (tools/build-wifi-log.py), the readings are forty seconds apart from the first minute, four and a half minutes in all, and
        // the test tone says when it is over.
        for (unsigned pass = 0; pass < 6; ++pass) {
            IOSleep(pass ? 40000 : 57000);
            const unsigned at = 60u + 40u * pass;
            char row[512];
            for (unsigned n = 0; n < 40; ++n) {
                row[0] = 0;
                if (!armcpu_stats_row(n, row, sizeof(row))) break;
                IOLog("Surface CPU: idle (%u s): %s\n", at, row);
            }
            for (unsigned n = 0; (n = surface_idle_row(n, row, sizeof(row))) != 0;) IOLog("Surface CPU: rest (%u s): %s\n", at, row);
            IOLog("Surface CPU: idle (%u s): %u MHz, hottest %u.%u C; the Wi-Fi thread's longer rests so far %u\n", at, megahertz(), hottest() / 10, hottest() % 10,
                  surface_wifi_rest_count());
            if (pass == 1) {
                surface_wifi_rest_set(1);
                IOLog("Surface CPU: idle: from here the Wi-Fi thread rests longer when it has nothing to do\n");
            }
            if (pass == 3 || pass == 4) {
                surface_idle_set(pass - 2);
                IOLog("Surface CPU: idle: from here idle cores wait in the firmware's retention state, %s\n", pass == 3 ? "all but the boot core" : "the boot core too");
            }
        }
        // 2026-12-27: the chip's system cache, for the GPU (SurfaceLlcc.cpp): read alone, last, after a line that says what comes.
        IOLog("Surface CPU: next: reading the system cache controller's state (its ACPI region, nothing written)\n");
        IOSleep(5000);
        surface_llcc_report();
        IOLog("Surface CPU: the look is over (%d: the tone that says so was asked for)\n", surface_tone_ask(10));
        gState = -7;
        thread_terminate(current_thread());
    }
    if (wanted == 5 || wanted == 6) {
        ownPlaces(wanted == 6);
        thread_terminate(current_thread());
    }
    if (wanted == 3) {
        IOLog("Surface CPU: perf:3 does nothing any more: its governor is perf:6 now, with the controller's own levels\n");
        gState = -6;
        thread_terminate(current_thread());
    }
    // Build 7d0087c on the device (2026-12-26, two starts of the entry "look"): the machine restarted, without a panic, between 5.6 s and the
    // next saving of the log, which is where the readings below were; none of their lines was saved, so which access did it is not known.
    // Now each kind of access is named first and the log is on the disk before it is made (as SurfaceDp.cpp does), the ones made before
    // without trouble first. With perf:2 all of it waits until the start's other work and the USB-C reports of the same entry are done.
    if (wanted == 2) IOSleep(145000);
    IOSleep(2200);
    if (!gFirst.shared.open(kShared, 0x1000) || !gFirst.bell.open(kBell[0], 0x1000)) gState = -2;
    gFirst.offset = 0x780;                                  // 0x81e08600 + 0x180: cpu_scp_lpri1, channel 0
    // Linux glymur.dtsi has one SCMI agent for all three clusters, its two shared sections at 0x81e08600 and 0x81e08780, and one mailbox,
    // receive block 0x17610000 and transmit block 0x19980000 (qcom-cpucp-mbox.c: a command word a channel from 0x100, the receive block's
    // map, state and enable words at 0x4000, 0x4400, 0x4c00).
#define SURFACE_CPU_NEXT(words) do { IOLog("Surface CPU: next: " words "\n"); IOSleep(5000); } while (0)
    {
        const Page &m = gFirst.shared;
        Page rx;
        const bool reach = m.base && gFirst.bell.base && rx.open(kReceive, 0x8000);
        IOLog("Surface CPU: looking: shared memory, both mailbox blocks mapped: %u (nothing is read yet)\n", unsigned(reach));
        if (reach) {
            SURFACE_CPU_NEXT("reading the shared memory's two sections (plain memory)");
            IOLog("Surface CPU: shared memory as found: section 0: %x %x %x %x %x %x %x %x; section 1: %x %x %x %x %x %x %x %x (fault %u)\n", readAt(m, 0x600), readAt(m, 0x604),
                  readAt(m, 0x608), readAt(m, 0x60c), readAt(m, 0x610), readAt(m, 0x614), readAt(m, 0x618), readAt(m, 0x61c), readAt(m, 0x780), readAt(m, 0x784), readAt(m, 0x788),
                  readAt(m, 0x78c), readAt(m, 0x790), readAt(m, 0x794), readAt(m, 0x798), readAt(m, 0x79c), unsigned(gFault));
            // Build 7e8f5b8 on the device (2026-12-26): both sections held what looks like arbitrary bytes (status words cda5b05f and 7575c0de), no
            // message channel; the receive block's first page read as zero; and the machine restarted, without a panic, where the transmit block's
            // command words were to be read (the log ends 0.8 s before that read; the start that followed began at once). Linux only ever writes
            // that block. It is not read any more, here or anywhere.
            IOSleep(5000);
            IOLog("Surface CPU: shared memory five seconds on: section 0: %x %x %x %x; section 1: %x %x %x %x (fault %u)\n", readAt(m, 0x600), readAt(m, 0x604), readAt(m, 0x608),
                  readAt(m, 0x60c), readAt(m, 0x780), readAt(m, 0x784), readAt(m, 0x788), readAt(m, 0x78c), unsigned(gFault));
            SURFACE_CPU_NEXT("reading the receive block's first page (0x17610100 on; read in build 7e8f5b8 without trouble)");
            IOLog("Surface CPU: receive block: commands %x,%x %x,%x %x,%x (fault %u)\n", readAt(rx, 0x100), readAt(rx, 0x104), readAt(rx, 0x108), readAt(rx, 0x10c), readAt(rx, 0x110),
                  readAt(rx, 0x114), unsigned(gFault));
            SURFACE_CPU_NEXT("reading the receive block's map word (0x17614000; never read before; Linux writes it)");
            IOLog("Surface CPU: receive block: map=%x,%x (fault %u)\n", readAt(rx, 0x4000), readAt(rx, 0x4004), unsigned(gFault));
            SURFACE_CPU_NEXT("reading the receive block's state word (0x17614400; never read before; Linux reads it)");
            IOLog("Surface CPU: receive block: state=%x,%x (fault %u)\n", readAt(rx, 0x4400), readAt(rx, 0x4404), unsigned(gFault));
            SURFACE_CPU_NEXT("reading the receive block's enable word (0x17614c00; never read before; Linux reads and writes it)");
            IOLog("Surface CPU: receive block: enable=%x,%x (fault %u)\n", readAt(rx, 0x4c00), readAt(rx, 0x4c04), unsigned(gFault));
        }
        // NOTHING IS WRITTEN to a shared memory that does not look like a message channel: its state word is 0 or 1 (free) with at most the error
        // bit, its flags 0 or 1, its length within the section. Arbitrary bytes there mean the memory is somebody else's on this machine, and
        // a state word that happened to have its lowest bit set would have let the first message be written over it.
        const uint32_t state = reach ? readAt(m, 0x784) : ~0u, flags = reach ? readAt(m, 0x790) : ~0u, length = reach ? readAt(m, 0x794) : ~0u;
        if (!reach || (state & ~3u) || (flags & ~1u) || length > 0x168 || gFault) {
            IOLog("Surface CPU: the shared memory Linux has for the reference board is no message channel on this machine (state %x, flags %x, length %x): nothing is written, no message is sent\n",
                  state, flags, length);
            gState = -5;
            thread_terminate(current_thread());
        }
        SURFACE_CPU_NEXT("the first message to the speed controller (the shared memory looks like a channel)");
    }
    scmi_channel c = channel(&gFirst);
    const int asked = gState ? gState : scmi_perf_query(&c, &gPerf);
    IOLog("Surface CPU: query=%d version=%x domains=%u fault=%u\n", asked, gPerf.version, gPerf.count, unsigned(gFault));
    for (uint32_t d = 0; d < gPerf.count && d < SCMI_DOMAINS; ++d) {
        const scmi_domain &o = gPerf.domain[d];
        IOLog("Surface CPU: domain %u \"%s\" flags=%x levels=%u top=%u MHz sustained=%u (%u MHz) limits=%u..%u level=%u fast=%llx/%llx %x %x\n", d, o.name, o.flags,
              o.levels, o.top_mhz, o.sustained_level, o.sustained_mhz, o.limit_low, o.limit_high, o.level, o.fast.level, o.fast.bell, o.fast.attributes, o.fast.bell_set);
    }
    if (asked || gFault || wanted != 1 || !gPerf.count || !gHot) {
        gState = asked ? asked : gFault ? -3 : !gHot ? -4 : 2;
        thread_terminate(current_thread());
    }
    // This machine's cores report cluster 1 (affinity 0x10000 to 0x10500), whose controller is the second one; try that domain first.
    const uint32_t order[2] = {gPerf.count > 1 ? 1u : 0u, 0u};
    for (unsigned n = 0; n < (gPerf.count > 1 ? 2u : 1u) && !gWay; ++n) {
        gDomain = order[n];
        gLevel = gPerf.domain[gDomain].sustained_level;
        gLow = gPerf.domain[gDomain].levels / 2;
        if (!gLevel) continue;
        if (useful("message to the first controller", scmi_perf_set(&c, gDomain, gLevel))) { gWay = 1; break; }
        if (gDomain && gOwn.shared.open(kShared, 0x1000) && gOwn.bell.open(kBell[gDomain], 0x1000)) {
            gOwn.offset = 0x120 + 0x60 * gDomain;           // 0x180 for the second controller, 0x1e0 for the third
            scmi_channel own = channel(&gOwn);
            uint32_t level = 0;
            // It may know the cluster by the same number or as its only one.
            gOwnDomain = gDomain;
            int there = scmi_perf_get(&own, gOwnDomain, &level);
            if (there) there = scmi_perf_get(&own, gOwnDomain = 0, &level);
            if (!there && useful("message to the cluster's controller", scmi_perf_set(&own, gOwnDomain, gLevel))) { gWay = 2; break; }
            if (there) IOLog("Surface CPU: the cluster's controller does not answer (%d)\n", there);
        }
        if (useful("fast channel", fastSet(gLevel) ? 0 : -1)) { gWay = 3; break; }
    }
    if (!gWay || gFault) {
        gState = gFault ? -3 : -5;
        IOLog("Surface CPU: the clock did not change, left as it is\n");
        thread_terminate(current_thread());
    }
    gState = 1;
    for (bool slow = false; !gFault;) {
        IOSleep(2000);
        gHot = hottest();
        if (!slow && (gHot > 900 || !gHot)) {
            slow = true;
            ++gThrottles;
            (void)setLevel(gLow);
        } else if (slow && gHot && gHot < 800) {
            slow = false;
            (void)setLevel(gLevel);
        }
    }
    gState = -3;
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void surface_perf_probe(void)
{
    const unsigned wanted = surfaceSwitch("perf");
    if (!wanted || wanted > 6) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else gState = -1;
}

extern "C" void surface_perf_report(void)
{
    if (!gState) return;
    IOLog("Surface CPU: state=%d way=%d %u -> %u MHz level=%u hottest=%u.%u C throttled=%u\n", gState, gWay, gBefore, gNow, gLevel, gHot / 10, gHot % 10, gThrottles);
}

// A key, a touch, the pad or a mouse: the governor keeps a middle speed for a moment (SurfaceGovernor.h). Costs one store.
extern "C" void surface_perf_person(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    __atomic_store_n(&gPersonAt, ns / 1000000, __ATOMIC_RELAXED);
}
