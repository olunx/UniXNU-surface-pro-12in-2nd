// SPDX-License-Identifier: BSD-2-Clause-Patent
// surface-perf=1: the processor's cores at the level their firmware calls sustained, instead of where the firmware left them. One step
// after the other until the measured clock rises: a message to the first controller, one to the cluster's own controller, the cluster's
// fast channel. The temperature sensors are read every two seconds; above 90 degrees the level goes back until they are under 80.
// surface-perf=2 only looks and measures.
#include "surface_scmi.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" {
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t value, uint64_t *fault_esr);
extern int cpu_number(void);
void surface_perf_probe(void);
void surface_perf_report(void);
}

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
    IOLog("Surface CPU: %s: result=%d, now %u MHz (cpu %d)\n", how, result, gNow, cpu_number());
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

void body(void *, wait_result_t)
{
    unsigned wanted = 0;
    PE_parse_boot_argn("surface-perf", &wanted, sizeof(wanted));
    IOSleep(3000);
    gBefore = megahertz();
    for (unsigned n = 0; n < 8; ++n) (void)gSensors[n].open(0x0c22c000 + 0x1000 * n, 0x1000);
    gHot = hottest();
    IOLog("Surface CPU: %u MHz as the firmware left it, hottest %u.%u C\n", gBefore, gHot / 10, gHot % 10);
    IOSleep(2200);
    if (!gFirst.shared.open(kShared, 0x1000) || !gFirst.bell.open(kBell[0], 0x1000)) gState = -2;
    gFirst.offset = 0x780;                                  // 0x81e08600 + 0x180: cpu_scp_lpri1, channel 0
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
    unsigned wanted = 0;
    if (!PE_parse_boot_argn("surface-perf", &wanted, sizeof(wanted)) || !wanted || wanted > 2) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else gState = -1;
}

extern "C" void surface_perf_report(void)
{
    if (!gState) return;
    IOLog("Surface CPU: state=%d way=%d %u -> %u MHz level=%u hottest=%u.%u C throttled=%u\n", gState, gWay, gBefore, gNow, gLevel, gHot / 10, gHot % 10, gThrottles);
}
