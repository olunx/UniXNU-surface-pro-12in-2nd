// SPDX-License-Identifier: BSD-2-Clause-Patent
// Built by tests/surface-hz.sh: SurfaceHz.cpp itself against a model of the display's clocks, timing interface and link, set up as the
// device had them in boot 46. The model counts frames at the rate the words written really make, and only while they fit together; it
// fails the test when the clock or the link's words change under a running picture, when anything else is written, or a stopped clock's
// block is touched.
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

typedef int kern_return_t, wait_result_t;
typedef void *thread_t;
enum { KERN_SUCCESS = 0, kIOMapAnywhere = 1, kIOMapInhibitCache = 2 };
struct Done {};
static uint64_t now_us;
static std::string lines;
extern "C" int IOLog(const char *f, ...) { char t[1024]; va_list a; va_start(a, f); assert(vsnprintf(t, sizeof t, f, a) < 1000); va_end(a); lines += t; return 0; }
static void passes(uint64_t us);
static void IOSleep(unsigned ms) { passes(ms * 1000ull); }
static void IODelay(unsigned us) { passes(us); }
static uint64_t mach_absolute_time() { return now_us; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 1000; }
static void thread_deallocate(thread_t) {}
static thread_t current_thread() { return nullptr; }
[[noreturn]] static void thread_terminate(thread_t) { throw Done(); }
static kern_return_t kernel_thread_start(void (*f)(void *, wait_result_t), void *a, thread_t *) { try { f(a, 0); } catch (Done &) {} return KERN_SUCCESS; }
struct IOMemoryMap { uint64_t at; uint64_t getVirtualAddress() { return at; } void release() { delete this; } };
struct IODeviceMemory { uint64_t at; static IODeviceMemory *withRange(uint64_t p, uint64_t) { return new IODeviceMemory{p}; } IOMemoryMap *map(int) { return new IOMemoryMap{at}; } void release() { delete this; } };
#include "SurfaceLookTables.h"
#include "SurfaceHzTables.h"
using namespace surfaceLook;
using namespace surfaceHz;

static std::map<uint64_t, uint32_t> regs, found;
static uint32_t m, n;                                              // what the clock really divides by: taken over with the update bit
static double frames;
static bool idle, video, panelSlow, silent, stuck, hungry, slowCore, noSums, summing; // hungry: pixels are missing until the memory's bandwidth is asked for; slowCore: until the core clock is up too
static unsigned busAsked, supply, pictures; static int busAnswer, supplyAnswer;                 // the link's state; a panel that does not take 90 Hz; one that does not answer; a clock that never updates
static struct { uint32_t control, enables, status, out_n, in_n, in_at; bool first; uint8_t out[20], in[20]; } aux;
static const uint64_t kI = kDpu + kIntf, kP = kDispcc + kDispPixelSource;

static double mhz() { return 1350.0 * m / (m + (~n & 0xffff)); }
static bool fits()                                                 // the ratio the panel is told, and the units, belong to the clock
{
    const double told = 270.0 * regs[kDp3 + kDpMvid] / regs[kDp3 + kDpNvid];
    const Units u = mhz() > 300 ? kUnits90 : kUnits60;
    return told / mhz() > 0.9999 && told / mhz() < 1.0001 && regs[kDp3 + kDpBoundary] == u.boundary && regs[kDp3 + kDpUnit] == u.unit && regs[kDp3 + kDpBoundary2] == u.boundary2;
}
static bool shows() { return (regs[kI + kIntfEnable] & 1) && video && fits() && !(panelSlow && mhz() > 300); }
static void passes(uint64_t us) { now_us += us; if (shows()) frames += double(us) * mhz() / (2356.0 * 1510); }
static bool ticks(uint32_t r) { const uint32_t v = regs[kDispcc + r]; return (v & 1) && !(v >> 31); }
static unsigned coreDivider() { return regs[kDispcc + kDispMdpSource + 4] & 0x1f; }
static bool missing() { return mhz() > 300 && ((hungry && !busAsked) || (slowCore && coreDivider() != 3)); }
extern "C" int surface_bus_on(const char *const *names, unsigned count) { assert(count == 3 && !strcmp(names[0], "MM0") && !strcmp(names[1], "SH0") && !strcmp(names[2], "MC0")); if (!busAnswer) ++busAsked; return busAnswer; }
extern "C" int surface_level_on(const char *name, unsigned level) { assert(!strcmp(name, "mmcx.lvl") && level == 256); if (!supplyAnswer) supply = level; return supplyAnswer; }
static uint32_t notes()
{
    return regs[kDp3 + kDpStatus2];
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p, uint32_t *out, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at >= kDispcc && at < kDispcc + 0x10000) { *out = regs[at]; return true; }
    if (at == kDpu + kNotes) { *out = shows() ? kNoteFrame | (missing() ? kNoteUnderrun : 0) | 0x101 : 0x101; return true; }
    for (const uint32_t p : kPipes) if (at >= kDpu + p && at < kDpu + p + 0x100) { assert(ticks(kDispMdp)); *out = regs[at]; return true; }
    if (at >= kI && at < kI + 0x300) { assert(ticks(kDispAhb) && ticks(kDispMdp)); *out = at == kI + kIntfFrames ? uint32_t(frames) : at == kI + kIntfStatus ? regs[kI + kIntfEnable] & 1 : regs[at]; return true; }
    assert(at >= kDp3 && at < kDp3 + 0x2000 && ticks(kDispLink) && ticks(kDispLinkBus) && ticks(kDispAux));
    const uint32_t r = uint32_t(at - kDp3);
    *out = r == 0x20 ? aux.status | aux.enables : r == 0x230 ? aux.control : r == 0x238 || r == 0x2bc ? 0 : r == kDpStatus2 ? notes() : regs[at];
    if (r == 0x234) { if (aux.first) { aux.first = false; *out = 0; } else if (aux.in_at < aux.in_n) { *out = aux.in_at << 16 | uint32_t(aux.in[aux.in_at]) << 8; ++aux.in_at; } else *out = 0xffu << 16; }
    return true;
}
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *p, uint32_t v, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    const bool still = !(regs[kI + kIntfEnable] & 1) && idle;
    if (at == kP + kSourceM || at == kP + kSourceN) { assert(still); regs[at] = v; return true; }
    if (at == kP) { assert(still && v == (regs[at] | 1)); if (stuck) regs[at] |= 1; else { m = regs[kP + kSourceM]; n = regs[kP + kSourceN]; } return true; }
    if (at == kDpu + kNotesClear) { assert(!(v & ~(kNoteUnderrun | kNoteFrame))); return true; }                                            // nobody else's notes
    if (at == kDispcc + kDispMdpSource + 4) { assert((v & ~0x1fu) == (regs[at] & ~0x1fu) && ((v & 0x1f) == 5 || ((v & 0x1f) == 3 && supply == 256))); regs[at] = v; return true; }
    if (at == kDispcc + kDispMdpSource) { assert(v == (regs[at] | 1)); return true; }
    if (at == kI + kIntfEnable) { assert(v ? video : idle); regs[at] = v; return true; }
    const uint32_t r = uint32_t(at - kDp3);
    if (r == kDpMvid || r == kDpBoundary || r == kDpUnit || r == kDpBoundary2) { assert(still); regs[at] = v; return true; }
    if (r == kDpState) {
        assert(v == kDpPushIdle || v == kDpSendVideo);
        idle = v == kDpPushIdle; video = !idle;
        regs[kDp3 + kDpStatus2] |= idle ? kDpIdleSent : kDpVideoReady;
        return true;
    }
    if (r == kDpStatus2) { assert(!(v & 9)); regs[at] = (regs[at] & 9 & ~(v >> 1)) | (v & 9u << 2); return true; }
    switch (r) {
    case 0x20: aux.status &= ~(v >> 1 & 0x09249249u); aux.enables = v & 0x24924924u; return true;
    case 0x230: aux.control = v; return true;
    case 0x234: if (v & 1) { aux.in_at = 0; aux.first = true; } else { if (v >> 31) aux.out_n = 0; aux.out[aux.out_n++] = uint8_t(v >> 8); } return true;
    case 0x238:
        if (v & 1u << 9) {
            const unsigned where = aux.out[1] << 8 | aux.out[2];
            const bool reading = aux.out[0] >> 4 & 1;
            assert(reading ? (where == 0x200 && aux.out[3] == 7) || (where == 0x240 && aux.out[3] == 6) : where == 0x270 && !aux.out[3] && aux.out[4] < 2);
            if (!silent && where != 0x200) {
                aux.in_n = 0;
                if (!reading) summing = aux.out[4];
                else { const uint8_t sums[7] = {uint8_t(missing() ? ++pictures : 7), 1, 2, 3, 4, 5, uint8_t((noSums ? 0 : 0x20) | (summing ? 3 : 0))}; memcpy(aux.in, sums, 7); aux.in_n = 7; }
                aux.status |= 1u << 3;
                return true;
            }
            const uint8_t good[8] = {0x41, 0, 0x77, 0x77, 0x81, 1, 0, 0}, lost[8] = {0x41, 0, 0x77, 0x77, 0x80, 0, 0, 0};
            aux.in_n = 0;
            if (silent) aux.status |= 1u << 9;
            else { memcpy(aux.in, shows() ? good : lost, 8); aux.in_n = 8; aux.status |= 1u << 3; }
        }
        return true;
    case 0x23c: case 0x240: case 0x24c: return true;
    }
    fprintf(stderr, "%swrite of %llx\n", lines.c_str(), (unsigned long long)at);
    assert(!"a write that is none of this driver's business");
    return false;
}
#include "hz.h"

static bool said(const char *t) { return lines.find(t) != std::string::npos; }
static void begin()
{
    regs.clear(); lines.clear(); aux = {}; now_us = 60000000; frames = 0; idle = false; video = true; panelSlow = silent = stuck = hungry = slowCore = noSums = summing = gFast = false; busAsked = supply = pictures = 0; busAnswer = supplyAnswer = 0;
    for (uint32_t r : {kDispAhb, kDispMdp, kDispAux, kDispLink, kDispLinkBus, kDispPixel}) regs[kDispcc + r] = 0x8000001;
    regs[kDispcc + kDispMdpSource + 4] = 0x100105; regs[kDispcc + kPllL] = 0x34; regs[kDispcc + kPllAlpha] = 0xa800;                      // 337 MHz
    regs[kP + 4] = 0x2301; m = regs[kP + kSourceM] = 0xb7a; n = regs[kP + kSourceN] = 0xc2e4; regs[kP + kSourceD] = 0xb76a;
    regs[kI + kIntfEnable] = 1; regs[kI + kIntfConfig2] = 0x101; regs[kI + kIntfHsync] = 0x49a0008; regs[kI + kIntfVperiod] = 0x1b245c;
    regs[kI + kIntfVstart] = 0xd3fc; regs[kI + kIntfVend] = 0x1b245b; regs[kI + kIntfHdisplay] = 0x4990050;
    regs[kDp3 + kDpMvid] = 0x72c4; regs[kDp3 + kDpNvid] = 0x912a; regs[kDp3 + kDpBoundary] = kUnits60.boundary; regs[kDp3 + kDpUnit] = kUnits60.unit; regs[kDp3 + kDpBoundary2] = kUnits60.boundary2;
    regs[kDpu + kPipes[1] + kPipeSize] = 0x5b80894; regs[kDpu + kPipes[1] + kPipeAddress] = 0x9000;
    aux.control = 1; gNow = 60; gHaveFound = false;
    found = regs;
}
static void asFound()
{
    for (auto &r : regs) if (r.first != kDp3 + kDpStatus2 && r.second != found[r.first]) { fprintf(stderr, "%s%llx: %x, was %x\n", lines.c_str(), (unsigned long long)r.first, r.second, found[r.first]); assert(!"left changed"); }
    assert(shows() && surface_hz_now() == 60);
}

// The picture off for a sleep, on the last core: nothing may sleep, map or log meanwhile.
static void nap()
{
    begin();
    assert(surface_screen_rest(1) == -1 && shows());                                                    // not made ready
    assert(!surface_screen_rest_ready() && !surface_screen_rest_ready());
    for (unsigned n = 0; n < 3; ++n) {
        const std::string before = lines;
        assert(!surface_screen_rest(1) && !shows() && idle && !(regs[kI + kIntfEnable] & 1));
        const double had = frames;
        passes(3600ull * 1000000);
        assert(frames == had && !surface_screen_rest(0) && shows() && !surface_screen_rest(0) && lines == before);
        asFound();
        surface_screen_rest_report();
        assert(said("screen: stopped and running again (0)") && said("the panel says of the link: 77 77 81, in step 1 (0): good"));
    }
    gBusy = 1; assert(surface_screen_rest(1) == -2 && shows()); gBusy = 0;
    regs[kI + kIntfEnable] = 0; assert(surface_screen_rest(1) == -3); regs[kI + kIntfEnable] = 1;                // no picture: left alone
    regs[kDispcc + kDispLink] |= 1u << 31; assert(surface_screen_rest(1) == -3); regs[kDispcc + kDispLink] &= ~(1u << 31);
    asFound();
    regs[kDp3 + kDpMvid] ^= 0x4000;                                                                       // it does not show again: tried four times, said
    assert(!surface_screen_rest(1) && surface_screen_rest(0) == -5); regs[kDp3 + kDpMvid] ^= 0x4000;
    lines.clear(); surface_screen_rest_report(); assert(said("DID NOT COME BACK (-5)") && said("try 4"));
}

int main()
{
    nap();
    gKept = {}; gNap = {};
    begin();
    assert(shows() && mhz() > 213.4 && mhz() < 213.5);
    // The try: 90 Hz for about twenty seconds, then every word as it was.
    const uint64_t from = now_us;
    assert(!surface_hz_set(90));
    assert(said("60.0 Hz before, 90.0 Hz now: IT RUNS") && said("over: 90.0 Hz to the end") && said("Surface 90 Hz: 60.0 Hz again") && !said("NOT") && !said("LOST") && now_us - from > 20000000);
    asFound();
    assert(said("at 60 Hz: pixels missing at 0 of") && said("part 1, as the firmware left things: pixels missing at 0 of") && said("0 of 11 differ") && !said("-1 of 11") && said("pipe 6000: size 5b80894") && busAsked == 1 && !summing);
    // Pixels missing until something is asked for: the parts say which.
    begin(); hungry = true; assert(!surface_hz_set(90) && !said("part 1, as the firmware left things: pixels missing at 0 of") && said("11 of 11 differ") && said("part 2, with the memory's bandwidth: pixels missing at 0 of")); asFound();
    begin(); slowCore = true; assert(!surface_hz_set(90) && !said("part 2, with the memory's bandwidth: pixels missing at 0 of") && said("part 3, with a faster core clock too: pixels missing at 0 of")); asFound();
    // Neither can be had: nothing is written for it. No checksums: said so.
    begin(); busAnswer = -2; supplyAnswer = -6; noSums = true; assert(!surface_hz_set(90) && said("asked for: -2") && said("was not raised (-6)") && !said("core clock 100105 to") && said("-1 of 11")); asFound();
    // To stay, asked for again, and back.
    begin(); assert(!surface_hz_tick()); assert(!surface_hz_set(91) && surface_hz_now() == 90 && surface_hz_tick() == 90 && shows() && mhz() > 320.1 && mhz() < 320.3 && regs[kP + kSourceM] == 4407 && busAsked == 1 && coreDivider() == 3);
    assert(!surface_hz_set(91) && surface_hz_now() == 90 && !surface_hz_set(60) && !surface_hz_tick()); asFound();
    // Nothing to go back from; not a rate.
    begin(); assert(!surface_hz_set(60) && said("nothing was changed") && surface_hz_set(120) == 1); asFound();
    // A panel that loses the picture at 90 Hz: back at once.
    begin(); panelSlow = true; const uint64_t then = now_us; assert(!surface_hz_set(91) && said("0.0 Hz now: it does not; back") && said("LOST") && now_us - then < 6000000); asFound();
    // One that does not answer over its side channel, and shows the frames: they count.
    begin(); silent = true; assert(!surface_hz_set(90) && said("no answer") && said("IT RUNS")); asFound();
    // Not begun at all: a slow core clock, a stopped clock, another timing, another divider.
    begin(); regs[kDispcc + kPllL] = 0x20; found = regs; assert(!surface_hz_set(90) && said("too slow for 90 Hz") && !said("to 90 Hz:")); asFound();
    begin(); regs[kDispcc + kDispLink] = 0x80000000; assert(!surface_hz_set(90) && said("stands still") && !said("to 90 Hz:"));
    begin(); regs[kI + kIntfVperiod] += 1178; assert(!surface_hz_set(90) && said("not as the panel's list has it"));
    begin(); regs[kP + kSourceM]++; assert(!surface_hz_set(90) && said("half as much again"));
    // A clock that never takes the new divider: the rate stays, so it is seen and put back.
    begin(); stuck = true; assert(!surface_hz_set(90) && said("clock NOT taken") && said("it does not; back"));
    puts("PASS: the built-in screen at 90 Hz: tried and taken back, kept, refused, and given up when the panel does not follow");
}
