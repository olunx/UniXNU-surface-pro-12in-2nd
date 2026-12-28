// SPDX-License-Identifier: BSD-2-Clause-Patent
// Built by tests/surface-perf.sh. The driver's own thread, from its start to minutes into the governor, against a model made from what
// the machine showed in boot 45 (build 8367275): the channel at 0x81e08800, 16 levels up to 3801 MHz, the clock left at 3900.
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

typedef uint64_t IOByteCount;
typedef int kern_return_t, wait_result_t;
typedef void *thread_t;
enum { KERN_SUCCESS = 0, kIOMapAnywhere = 1, kIOMapInhibitCache = 2 };
struct Done {};
static uint64_t now_ms, stop_ms;
static std::string lines;
static std::vector<std::pair<uint64_t, uint32_t>> asked;          // when, what level the controller took
static uint32_t shared[1024], level = 13, sensor = 296, perfSwitch = 6, phase;
static bool deafFast, deafAll, silent;
static uint32_t fastWord;
static uint32_t busyShare[8];
static std::function<void()> world = [] {};
static const uint32_t kMhz[16] = {355, 883, 1132, 1382, 1593, 1785, 1996, 2188, 2400, 2611, 2822, 3033, 3225, 3436, 3628, 3801};
static uint32_t clockLeft = 3900;                                  // until somebody asks for a level
static bool touched;

extern "C" int IOLog(const char *f, ...) { char t[1024]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); lines += "[" + std::to_string(now_ms) + "] " + t; return 0; }
static void IOSleep(unsigned ms) { now_ms += ms; world(); if (now_ms >= stop_ms) throw Done(); }
static void IODelay(unsigned) {}
static uint64_t mach_absolute_time() { return now_ms; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 1000000; }
static void thread_deallocate(thread_t) {}
static thread_t current_thread() { return nullptr; }
[[noreturn]] static void thread_terminate(thread_t) { throw Done(); }
static kern_return_t kernel_thread_start(void (*f)(void *, wait_result_t), void *a, thread_t *) { try { f(a, 0); } catch (Done &) {} return KERN_SUCCESS; }
static uint32_t modelMegahertz() { return touched ? kMhz[level] * 1135 / 1000 : clockLeft; }     // the clock runs faster than the table says (boot 46)
unsigned surfaceSwitch(const char *n, unsigned otherwise = 0) { return strcmp(n, "perf") ? otherwise : perfSwitch; }

struct IOMemoryMap { uint64_t at; uint64_t getVirtualAddress() { return at; } void release() {} };
struct IODeviceMemory { uint64_t at; static IODeviceMemory *withRange(uint64_t p, uint64_t) { return new IODeviceMemory{p}; } IOMemoryMap *map(int) { return new IOMemoryMap{at}; } void release() { delete this; } };

static void take(uint32_t n) { if (!deafAll && n < 16) { level = n; touched = true; asked.push_back({now_ms, n}); } }
static void answer()                                               // the controller, as tests/surface-scmi.c has it
{
    uint32_t *m = shared + 0x800 / 4;
    const uint32_t id = m[6] & 0xff, d = m[7], a = m[8];
    uint32_t *p = m + 8, n = 0; int status = 0;
    if (silent) return;
    if (id == 0) { p[0] = 0x40000; n = 1; }
    else if (id == 1) { p[0] = 1; p[1] = p[2] = p[3] = 0; n = 4; }
    else if (d) status = -2;
    else if (id == 3) { const uint32_t w[8] = {0xea000000u, 0, 3955000, 17, 0, 0, 0, 0}; memcpy(p, w, 32); memcpy(p + 4, "PDP0", 5); n = 8; }
    else if (id == 4) { p[0] = 16 - a; for (uint32_t k = 0; a + k < 16; ++k) { const uint32_t w[5] = {a + k + 1, 0, 0, kMhz[a + k] * 1000, a + k}; memcpy(p + 1 + 5 * k, w, 20); } n = 1 + 5 * (16 - a); }
    else if (id == 6) { p[0] = p[1] = 0; n = 2; }                  // no limits named
    else if (id == 7) { if (a > 15) status = -2; else take(a); }
    else if (id == 8) { p[0] = level; n = 1; }
    else if (id == 0xb) { const uint32_t w[11] = {5, 0, 0x1a980118, 0, 4, 0x1a98011c, 0, 0xf}; memcpy(p, w, 44); n = 11; }
    m[7] = uint32_t(status); m[5] = 8 + 4 * n; m[1] = 1;
}
extern "C" {
bool yoga_safe_mmio_rd32(const volatile uint32_t *p, uint32_t *out, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at >= 0x81e08000 && at < 0x81e09000) { *out = shared[(at - 0x81e08000) / 4]; return true; }
    if (at >= 0x0c22c000 && at < 0x0c234000) { *out = (at & 0xfff) == 0xa0 && sensor ? 1u << 21 | sensor : 0; return true; }
    fprintf(stderr, "read of %llx\n", (unsigned long long)at); assert(!"a read of something the driver has no business with"); return false;
}
bool yoga_safe_mmio_wr32(volatile uint32_t *p, uint32_t v, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at >= 0x81e08800 && at < 0x81e08980) { shared[(at - 0x81e08000) / 4] = v; return true; }
    if (at == 0x1a980104) { answer(); return true; }
    if (at == 0x1a980118) { fastWord = v; return true; }
    if (at == 0x1a98011c) { assert(v == 0xf); if (!deafFast) take(fastWord); return true; }
    assert(!"a write to something the driver has no business with"); return false;
}
struct processor { unsigned number; };
static processor cores[6] = {{0}, {1}, {2}, {3}, {4}, {5}};
processor *processor_array[64] = {cores, cores + 1, cores + 2, cores + 3, cores + 4, cores + 5};
static uint64_t used[8][2], counted[8];
void processor_cpu_load_info(processor *c, unsigned int t[4])
{
    const uint64_t spent = now_ms - counted[c->number]; counted[c->number] = now_ms;   // thousandths of a second here; the shares are the same
    used[c->number][0] += spent * busyShare[c->number] / 1000; used[c->number][1] += spent - spent * busyShare[c->number] / 1000;
    t[0] += unsigned(used[c->number][0]); t[2] += unsigned(used[c->number][1]);
}
int surface_cpu_governor = 1;
void surface_wifi_rest_set(unsigned) {} unsigned surface_wifi_rest_count(void) { return 0; } unsigned armcpu_stats_row(unsigned, char *, unsigned) { return 0; }
void surface_idle_set(unsigned) {} unsigned surface_idle_row(unsigned, char *, unsigned) { return 0; } void surface_llcc_report(void) {} int surface_tone_ask(int) { return 0; }
uint32_t surface_sleep_phase(void) { return phase; }
}
#include "perf.h"

static void begin(uint64_t until)
{
    memset(shared, 0, sizeof shared); shared[0x804 / 4] = 1;
    now_ms = 0; stop_ms = until; lines.clear(); asked.clear(); level = 13; touched = false; sensor = 296; phase = 0; deafFast = deafAll = silent = false;
    memset(busyShare, 0, sizeof busyShare); surface_cpu_governor = 1; world = [] {};
    gFault = false; gState = gWay = 0; gChanges = gWindows = gThrottles = 0; gSetting = {}; gGovernor = {}; gTable = {}; gPersonAt = 0; gPerf = {};
    memset(gSpent, 0, sizeof gSpent); memset(used, 0, sizeof used); memset(counted, 0, sizeof counted);
}
static bool said(const char *t) { return lines.find(t) != std::string::npos; }

int main()
{
    // An idle machine, then a busy core, then hot, a sleep, switched off and on: one start, the changes at the times below.
    begin(420000);
    uint32_t idleAt = 0, busyAt = 0, hotAt = 0, hotterAt = 0, asleepAt = 0, awakeAt = 0, offAt = 0, onAt = 0, personAt = 0;
    world = [&] {
        busyShare[2] = now_ms >= 200000 && now_ms < 240000 ? 950 : 20;
        sensor = now_ms >= 215000 && now_ms < 225000 ? 930 : now_ms >= 225000 && now_ms < 232000 ? 1010 : 420;
        phase = now_ms >= 260000 && now_ms < 270000 ? (now_ms < 265000 ? 1 : 2) : 0;
        if (now_ms >= 266000 && now_ms < 266100) level = 9;        // the firmware had the cores off: a level of its own
        surface_cpu_governor = !(now_ms >= 300000 && now_ms < 310000);
        if (now_ms >= 330000 && now_ms < 332000) surface_perf_person();
        if (now_ms == 199900 || now_ms == 199960) idleAt = level;
        if (now_ms / 1000 == 210) busyAt = level;
        if (now_ms / 1000 == 222) hotAt = level;
        if (now_ms / 1000 == 230) hotterAt = level;
        if (now_ms / 1000 == 263) asleepAt = level;
        if (now_ms / 1000 == 285) awakeAt = level;
        if (now_ms / 1000 == 305) offAt = level;
        if (now_ms / 1000 == 320) onAt = level;
        if (now_ms / 1000 == 331) personAt = level;
    };
    surface_perf_probe();
    assert(said("domain 0 \"PDP0\"") && said("levels (what is asked for:MHz): 0:355 1:883") && said("15:3801") && said("the levels' own numbers 1..16, 0 left unread"));
    assert(said("level 0 asked (0): 402 MHz; level 13 asked (0): 3899 MHz; the controller says level 13 (0); the clock follows"));
    assert(said("governor: begins: floor 1132 MHz, middle 2188 MHz, ceiling 3436 MHz by the controller's table (level 13, the clock measured there 3899 MHz, as the firmware left it 3900 MHz)"));
    assert(asked[0].second == 0 && asked[1].second == 13 && asked[0].first >= 160000);         // nothing before the look's five-second notices
    assert(idleAt <= 3 && kMhz[idleAt] >= 1000);                   // at rest: the floor or one above it
    assert(busyAt == 13 && hotAt == 7 && hotterAt == 2);           // one busy core: the ceiling; hot: the middle; too hot: the floor
    assert(asleepAt == 13 && awakeAt <= 3 && offAt == 13 && onAt <= 3 && personAt == 7);
    assert(said("governor: off, at the ceiling") && said("governor: on again") && said("by the fast channel") && gSetting.unlike == 0 && !gSetting.messages);
    for (auto &a : asked) assert(a.second <= 13);
    assert(gState == 1);

    // The fast channel is not followed: messages take over, and it goes on.
    begin(260000);
    deafFast = true;
    surface_perf_probe();
    assert(gSetting.messages && gSetting.unlike == 2 && level <= 3 && gState == 1 && said("messages from here on"));

    // The clock does not follow at all: the level found is asked for again, there is no governor.
    begin(300000);
    deafAll = true;
    surface_perf_probe();
    assert(gState == -5 && said("did not follow") && !said("governor: begins") && level == 13);

    // The channel is somebody else's memory: not one write (the model would have stopped a write elsewhere; none came here either).
    begin(300000);
    shared[0x804 / 4] = 0x81dd5a01;
    surface_perf_probe();
    assert(gState == -5 && asked.empty() && shared[0x810 / 4] == 0 && said("no free message channel"));

    // The controller falls silent in the middle: messages end after a few failures, the last word is the ceiling by the fast channel.
    begin(300000);
    world = [] { if (now_ms > 220000) silent = true; };
    surface_perf_probe();
    assert(gState == -3 && said("governor: ended") && level == 13);

    // perf:5 is as it was: one step down and back, no governor.
    begin(300000);
    perfSwitch = 5; clockLeft = 3225;
    surface_perf_probe();
    assert(gState == 2 && said("from the table: level 13 is 3436 MHz") && !said("governor"));
    puts("PASS: processor speed: the look, the step down and back, the governor at rest, busy, hot, too hot, asleep, off, with a person; no fast channel, a deaf clock, somebody else's memory, a controller that falls silent");
    return 0;
}
