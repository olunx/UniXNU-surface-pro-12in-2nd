// SPDX-License-Identifier: BSD-2-Clause-Patent
// What is switched off for the length of a sleep, and what the chip itself did meanwhile (2026-12-29; not run on the machine yet).
//
// A sleep with the cover closed took about 4 W (three nights' worth of readings, 2026-12-26 and 27): the cores were off and nearly everything
// else was not. This file takes the parts down one after the other and brings them back in the opposite order:
//
//     sudo sysctl kern.surface_sleep_save=N      from now on, until the next start (the start's own value: 1 without nap, 3 with nap in the list, and nap:2 is 1, nap:3 is 2 and so on)
//     0   nothing, as before
//     1   the picture is no longer fetched and sent (SurfaceHz.cpp), and the last core waits in the firmware's rest state, woken by the pins
//         and the power key (SurfaceSleep.cpp)
//     2   and the GPU's core and its controller are off (YogaAdrenoRuntime.cpp), and the USB port without the system disk rests if it is empty
//         (SurfaceUsbInput.cpp)
//     3   and the USB system disk's link rests (YogaUsbTransport.cpp). If the disk does not come back the system has lost its disk.
//     4   and the last core asks for the state in which the whole cluster goes down. If its timer does not run there, nothing but the pins and the
//         power key's interrupt wakes the machine: a long press of the power key is the way out.
// The chip's own deep sleep (its main supply off, memory refreshing itself) needs all of this and more: every other vote for that supply taken
// back, among them the USB controller's under the system disk. Not attempted here.
//
// surface_save_down and surface_save_up run on the last core with interrupts masked, the other cores off and every program stopped (the CPU
// driver's wait calls them through SurfaceSleep.cpp). So nothing they do can meet another thread, and nothing may block, map or log there; what
// happened is kept and told afterwards. A step that says no leaves its part running and the sleep goes on.
//
// Read as well, before and after: how often and how long the chip was in its deep sleep states, and each of its processors in its own (the
// always-on processor's record and the items in shared memory, by Linux's qcom_stats.c), and which of the supply domains of the global clock
// block are on. That says who keeps the chip awake.
#include "QcomSmem.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <stdint.h>

extern "C" {
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
int surface_screen_rest_ready(void);                        // SurfaceHz.cpp
int surface_screen_rest(int rest);
void surface_screen_rest_report(void);
int surface_gpu_rest(int rest);                             // YogaAdrenoRuntime.cpp
void surface_gpu_rest_report(void);
int surface_usb_port_rest_ready(void);                      // SurfaceUsbInput.cpp
int surface_usb_port_rest(int rest);
void surface_usb_port_rest_report(void);
int surface_disk_rest(int rest);                            // YogaUsbTransport.cpp
void surface_disk_rest_report(void);
int surface_idle_wait(uint32_t state);                      // SurfaceIdle.cpp
int surface_save_set(int level);
int surface_save_level(void);
void surface_save_down(void);
void surface_save_up(void);
int surface_save_wait(void);
void surface_save_report(void);
}

namespace {
constexpr uint64_t kStats = 0x0c30f000, kSmem = 0xffe00000, kGcc = 0x00100000;
constexpr uint32_t kStatsFirst = 0x48, kSmemBytes = 0x200000, kGccBytes = 0xe3000;
constexpr uint32_t kRetention = 0x00000004, kCluster = 0x01000054;      // Linux's glymur.dtsi: cpu_c4 and cluster_cl5
constexpr int kMost = 4;

// A record: which state, how often, when last begun and ended, how long in all (19.2 MHz ticks).
struct Record { uint32_t name, count; uint64_t began, ended, spent; };
static_assert(sizeof(Record) == 32, "the record of qcom_stats.c");
struct Who { const char *name; uint16_t item, processor; };
constexpr Who kWho[] = {{"modem", 605, 1}, {"sound", 606, 2}, {"compute", 607, 5}, {"GPU", 609, 0}, {"display", 610, 0}, {"cores", 631, QCOM_SMEM_HOST_GLOBAL}};
constexpr unsigned kWhos = sizeof(kWho) / sizeof(kWho[0]), kStates = 3;
struct Domain { const char *name; uint32_t offset; };
constexpr Domain kDomains[] = {
    {"PCIe 3a", 0xdc004}, {"PCIe 3b", 0x94004}, {"PCIe 4", 0x88004}, {"PCIe 5", 0xc3004}, {"PCIe 6", 0x8a004}, {"internal disk", 0x77008}, {"USB 2 port", 0xbc004},
    {"USB pair", 0x9a010}, {"USB 0", 0x3f01c}, {"USB 1", 0xe2010}, {"USB 2", 0xe1010}, {"USB4 0", 0x2b008}, {"USB4 1", 0x2d008}, {"USB4 2", 0xe0008}};

volatile uint8_t *gStats, *gSmem, *gGcc;
int gLevel, gUsed;                                          // asked for; what the sleep under way was begun with
bool gReady, gFaulted;
struct Seen { Record state[kStates], who[kWhos]; } gBefore, gAfter;
struct { uint32_t waits, refused; int last; uint32_t state; } gWait;
struct { int gpu, port, disk, screen; } gDown, gUp;

volatile uint8_t *mapped(uint64_t physical, uint32_t bytes)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
    if (memory) memory->release();
    return map ? reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress()) : nullptr;
}
uint32_t word(const volatile uint8_t *at)
{
    uint32_t v = 0;
    uint64_t esr = 0;
    if (yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(at), &v, &esr)) return v;
    gFaulted = true;
    return 0;
}
void record(const volatile uint8_t *at, Record &r)
{
    const auto pair = [&](uint32_t o) { return uint64_t(word(at + o + 4)) << 32 | word(at + o); };
    r = Record{word(at), word(at + 4), pair(8), pair(16), pair(24)};
}
void look(Seen &s)
{
    s = Seen{};
    if (gStats && !gFaulted) for (unsigned n = 0; n < kStates; ++n) record(gStats + kStatsFirst + sizeof(Record) * n, s.state[n]);
    const QcomSmem memory = {gSmem, kSmemBytes};
    for (unsigned n = 0; gSmem && n < kWhos; ++n) {
        const bool all = kWho[n].processor == QCOM_SMEM_HOST_GLOBAL;
        QcomSmemPartition part;
        uint32_t at = 0, bytes = 0;
        // The item in the memory the two share, or else in everybody's.
        if ((all || qcom_smem_partition(&memory, QCOM_SMEM_HOST_APPS, kWho[n].processor, &part) || qcom_smem_find(&memory, &part, kWho[n].item, &at, &bytes)) &&
            (qcom_smem_partition(&memory, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &part) || qcom_smem_find(&memory, &part, kWho[n].item, &at, &bytes))) continue;
        if (bytes >= sizeof(Record)) record(gSmem + at, s.who[n]);
    }
}
// Milliseconds spent between the two looks: a state that is on as it is read has not been added yet.
uint64_t spent(const Record &a, const Record &b) { return b.spent > a.spent ? (b.spent - a.spent) / 19200 : 0; }

void ready()
{
    if (gReady) return;
    gReady = true;
    gStats = mapped(kStats, 0x1000);
    gSmem = mapped(kSmem, kSmemBytes);
    gGcc = mapped(kGcc, kGccBytes);
}
}

// 0 done, 1 not a level.
int surface_save_set(int level)
{
    if (level < 0 || level > kMost) return 1;
    ready();
    int screen = 0, port = 0;
    if (level >= 1) screen = surface_screen_rest_ready();
    if (level >= 2) port = surface_usb_port_rest_ready();
    __atomic_store_n(&gLevel, level, __ATOMIC_RELEASE);
    IOLog("Surface save: level %d from the next sleep on (0 to %d); made ready: screen %d, other USB port %d, the chip's record %u, shared memory %u\n", level, kMost, screen, port,
          unsigned(gStats != nullptr), unsigned(gSmem != nullptr));
    return 0;
}
int surface_save_level(void) { return gLevel; }

void surface_save_down(void)
{
    gUsed = __atomic_load_n(&gLevel, __ATOMIC_ACQUIRE);
    gWait = {};
    gDown = gUp = {1, 1, 1, 1};                             // 1: not asked for
    if (gReady) look(gBefore);
    gWait.state = gUsed >= 4 ? kCluster : gUsed >= 1 ? kRetention : 0;
    if (gUsed >= 2) gDown.gpu = surface_gpu_rest(1);
    if (gUsed >= 1) gDown.screen = surface_screen_rest(1);
    if (gUsed >= 2) gDown.port = surface_usb_port_rest(1);
    if (gUsed >= 3) gDown.disk = surface_disk_rest(1);
}

void surface_save_up(void)
{
    // The disk first: everything else can wait for it, nothing can do without it. The picture last, with the GPU back.
    if (!gDown.disk) gUp.disk = surface_disk_rest(0);
    if (!gDown.port) gUp.port = surface_usb_port_rest(0);
    if (!gDown.gpu) gUp.gpu = surface_gpu_rest(0);
    if (!gDown.screen) gUp.screen = surface_screen_rest(0);
    if (gReady) look(gAfter);
}

// One wait of the last core for whatever is pending next. 1: waited; 0: the caller takes the ordinary instruction.
int surface_save_wait(void)
{
    if (!gWait.state) return 0;
    const int answer = surface_idle_wait(gWait.state);
    ++gWait.waits;
    if (!answer) return 1;
    gWait.last = answer;
    // Eight refusals: the next lighter state, then none, for the rest of this sleep.
    if (++gWait.refused % 8 == 0) gWait.state = gWait.state == kCluster ? kRetention : 0;
    return 0;
}

void surface_save_report(void)
{
    if (!gReady) return;
    IOLog("Surface save: level %d; the last core waited %u times in state %x, %u refused (%d)\n", gUsed, gWait.waits, gWait.state, gWait.refused, gWait.last);
    if (gUsed >= 1) surface_screen_rest_report();
    if (gUsed >= 2) surface_gpu_rest_report();
    if (gUsed >= 2) surface_usb_port_rest_report();
    if (gUsed >= 3) surface_disk_rest_report();
    char text[320];
    int used = 0;
    const auto add = [&](const char *f, auto... a) { if (used >= 0 && used < int(sizeof(text)) - 1) used += snprintf(text + used, sizeof(text) - unsigned(used), f, a...); };
    text[0] = 0;
    for (unsigned n = 0; n < kStates; ++n) {
        const Record &a = gBefore.state[n], &b = gAfter.state[n];
        char name[5] = {};
        for (unsigned i = 0; i < 4; ++i) { const char c = char(b.name >> 8 * i); name[i] = c > ' ' && c < 127 ? c : 0; }
        add(" %s %u times (%u in all), %llu ms;", name[0] ? name : "?", b.count - a.count, b.count, static_cast<unsigned long long>(spent(a, b)));
    }
    IOLog("Surface save: the chip's own sleep states over this sleep:%s%s\n", text, gFaulted ? " its record does not answer" : gStats ? "" : " no record");
    used = 0;
    text[0] = 0;
    for (unsigned n = 0; n < kWhos; ++n) {
        const Record &a = gBefore.who[n], &b = gAfter.who[n];
        if (!b.count && !b.spent) add(" %s none;", kWho[n].name);
        else add(" %s %u times, %llu ms%s;", kWho[n].name, b.count - a.count, static_cast<unsigned long long>(spent(a, b)), b.began > b.ended ? " and asleep now" : "");
    }
    IOLog("Surface save: its processors' own sleep:%s\n", text);
    used = 0;
    text[0] = 0;
    for (const Domain &d : kDomains) if (gGcc && word(gGcc + d.offset) >> 31) add(" %s,", d.name);
    IOLog("Surface save: supply domains that are on:%s\n", text);
}
