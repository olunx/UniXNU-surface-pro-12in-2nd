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
static uint32_t periodNow, flushes;                                // the frame's length the timing interface really counts to; how often its path was told
static bool own, dark, anew, strict;                                       // own: a panel that draws its lines at a rate of its own whatever it is told (what build 9366261 showed), and takes the link's only when it wakes to a link that was dark
static double ownMhz;                                             // strict: and it makes no picture of slower lines either
static bool lazy, picky, named;                                    // lazy: the interface takes a new period only when its path is told; picky: a panel that makes no picture of units of two fillings; named: CTL_INTF_FLUSH has the screen's bit
static bool idle, video, panelSlow, silent, stuck, noSums, summing, asleep, sulky, vague, slept, deaf;      // slept: it was put to sleep at some time; deaf: it gives no word of its lanes
static uint8_t levels[4], spread; static bool clocked; static int patternNow, trainFails; static bool eq, recovered, varies; static double trainedFor; static uint8_t dpcd[0x800];   // the link's training as the panel sees it; trainedFor: the pixel clock it took up then. The link's state; a panel that does not take 90 Hz; one that does not answer; a clock that never updates; one without sums; one that sleeps; one that does not wake; one that shows 90 Hz only when told that the timing may vary
static struct { uint32_t control, enables, status, out_n, in_n, in_at; bool first; uint8_t out[20], in[20]; } aux;
static const uint64_t kI = kDpu + kIntf, kP = kDispcc + kDispPixelSource;

static double mhz() { return 1350.0 * m / (m + (~n & 0xffff)); }
static bool measured() { return !(regs[kDp3 + kDpSetup] & kDpClockTold); }      // the sender works out the clock's ratio itself
static bool fits()                                                 // the words are a set this driver may write for the clock that runs
{
    const double told = 270.0 * regs[kDp3 + kDpMvid] / regs[kDp3 + kDpNvid];
    if ((regs[kDp3 + kDpSetup] & kDpClockTold) % kDpClockTold || measured() != !(regs[kDp3 + kDpMisc] & 1)) return false;       // both bits and the word to the panel, or none
    for (const Probe &p : kProbes)
        if (p.khz > mhz() * 999.9 && p.khz < mhz() * 1000.1 && regs[kDp3 + kDpBoundary] == p.units.boundary && regs[kDp3 + kDpUnit] == p.units.unit && regs[kDp3 + kDpBoundary2] == p.units.boundary2 &&
            told / mhz() > p.told / 1000.0 - 0.0006 && told / mhz() < p.told / 1000.0 + 0.0006 && (p.how == 1) == measured()) return true;
    return false;
}
// What a panel can make a picture of: the clock it is told is the clock, and the units carry at least what a line needs.
static bool right()
{
    if (own) return mhz() < ownMhz * 1.0305 && (!strict || mhz() > ownMhz * 0.97);                       // faster than its own lines by no more than a frame's blanking
    const double told = measured() ? mhz() : 270.0 * regs[kDp3 + kDpMvid] / regs[kDp3 + kDpNvid], need = (regs[kDp3 + kDpUnit] + 1) * mhz() * 3 / 1080;
    const uint32_t first = regs[kDp3 + kDpBoundary] & 0xff, second = regs[kDp3 + kDpBoundary2];
    const double mean = second & 1 ? ((second >> 16 & 15) * first + (second >> 20 & 15) * (first - 1.0)) / ((second >> 16 & 15) + (second >> 20 & 15)) : first;
    return told / mhz() > 0.9999 && told / mhz() < 1.0001 && mean >= need;
}
static uint32_t linesNow() { return periodNow / 1178; }
static bool listed() { return linesNow() == 1510 && ((mhz() > 213.4 && mhz() < 213.6) || (mhz() > 320.1 && mhz() < 320.3)); }
static bool shows() { return (regs[kI + kIntfEnable] & 1) && video && fits() && !(panelSlow && mhz() > 300); }
static void passes(uint64_t us) { now_us += us; if (shows()) frames += double(us) * mhz() / (2.0 * periodNow); }
static bool ticks(uint32_t r) { const uint32_t v = regs[kDispcc + r]; return (v & 1) && !(v >> 31); }
// The panel's own controller has taken up the timing that is on the link: trained with it, or told to follow whatever comes.
// A timing that is not in its list it follows only when told that the timing may vary, and never one whose lines are not what the link says.
static bool follows()
{
    if (own) return shows() && right() && !asleep && eq;
    return shows() && right() && !asleep && (trainedFor == mhz() || varies) && !(vague && mhz() > 300 && !varies) && (listed() || varies) && regs[kDp3 + kDpTotal] >> 16 == linesNow() && !(picky && (regs[kDp3 + kDpBoundary2] & 1));
}
static uint32_t notes()
{
    return regs[kDp3 + kDpStatus2];
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p, uint32_t *out, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at >= kDispcc && at < kDispcc + 0x10000) { *out = regs[at]; return true; }
    if (at == kDpu + kNotes) { *out = shows() ? kNoteFrame | 0x101 : 0x101; return true; }
    for (const uint32_t p : kPipes) if (at >= kDpu + p && at < kDpu + p + 0x100) { assert(ticks(kDispMdp)); *out = regs[at]; return true; }
    for (const uint32_t c : kCtls) if (at == kDpu + c + kCtlIntf) { assert(ticks(kDispMdp)); *out = regs[at]; return true; }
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
    if (at == kI + kIntfEnable) { assert(v ? video : idle); if (v && !(regs[at] & 1)) frames = 0; regs[at] = v; return true; }      // its count of frames starts anew
    if (at == kI + kIntfVperiod) { assert(still && v % 1178 == 0 && v / 1178 >= 1510); regs[at] = v; if (!lazy) periodNow = v; return true; }     // never fewer lines than the picture and its blanking
    if (at == kDpu + kCtls[2] + kCtlIntfFlush) { assert(v == kCtlScreen); named = true; return true; }                                        // the screen's own path, its own interface, nothing else
    if (at == kDpu + kCtls[2] + kCtlFlush) { assert(v == kCtlFlushIntf && named); named = false; periodNow = regs[kI + kIntfVperiod]; ++flushes; return true; }
    const uint32_t r = uint32_t(at - kDp3);
    if (r == kDpMainLink) {                                 // the sender's reset takes some of its words along
        assert(still || !video);
        if (!(v & kDpLinkOn)) { recovered = eq = false; trainedFor = 0; if (asleep) dark = true; }      // the sender off: nothing on the lanes
        if (v & kDpLinkReset) { regs[kDp3 + kDpBoundary] = regs[kDp3 + kDpMvid] = 0; recovered = eq = clocked = false; trainedFor = 0; }      // and the panel loses its hold of the link
        regs[at] = v; return true;
    }
    if (r == kDpMvid || r == kDpBoundary || r == kDpUnit || r == kDpBoundary2) { assert(still); regs[at] = v; return true; }
    if (r == kDpTotal) { assert(still && (v & 0xffff) == 2356); regs[at] = v; return true; }
    if (r == kDpSetup) { assert(still && (v | kDpClockTold) == (found[at] | kDpClockTold)); regs[at] = v; return true; }      // none of its other bits
    if (r == kDpMisc) { assert(still && (v | 1) == (found[at] | 1)); regs[at] = v; return true; }
    if (r == kDpState) {
        assert(v == kDpPushIdle || v == kDpSendVideo || ((!v || v == kDpPattern1 || v == kDpPattern4) && !(regs[kI + kIntfEnable] & 1)));
        // A panel that hears nothing over the side channel locks to the patterns themselves, the first and then the other, if it is awake.
        if (v == kDpPattern1) clocked = true;
        if (silent && !asleep && clocked && v == kDpPattern4 && (regs[kDp3 + kDpMainLink] & kDpLinkOn)) { recovered = eq = true; trainedFor = mhz(); }
        patternNow = v == kDpPattern1 ? 1 : v == kDpPattern4 ? 4 : 0;
        regs[kDp3 + kDpReady] = patternNow ? v << kDpPatternOut : 1;
        if (!v || patternNow) { video = false; return true; }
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
            const unsigned where = aux.out[1] << 8 | aux.out[2], n = aux.out[3] + 1u;
            aux.in_n = 0;
            if (silent) { aux.status |= 1u << 9; return true; }
            aux.status |= 1u << 3;
            if (!(aux.out[0] >> 4 & 1)) {                   // told: only these registers, and none of them under a running picture but the checksums'
                assert(where == 0x270 || ((where == 0x600 || (where >= 0x100 && where + n <= 0x10b)) && !(regs[kI + kIntfEnable] & 1)));
                if (where == 0x102 && n == 5) assert(!memcmp(aux.out + 5, levels, 4));                        // the lanes' levels as they were found, never others
                else assert(where != 0x103 && (where != 0x102 || n == 1));
                if (where == 0x100) assert(aux.out[4] == 0x0a && aux.out[5] == 0x84);
                if (where == 0x107) assert(n == 2 && !(aux.out[4] & 0x7f & ~spread) && aux.out[5] == 1);
                for (unsigned i = 0; i < n; ++i) dpcd[where + i] = aux.out[4 + i];
                if (where == 0x270) summing = aux.out[4];
                if (where == 0x600) {
                    if (aux.out[4] == 2) { asleep = slept = true; dark = false; recovered = eq = false; trainedFor = 0; memset(dpcd + 0x100, 0, 0x10); }      // and forgets how it was trained
                    else { if (asleep && dark) anew = true; asleep = sulky; }
                }
                if (where == 0x102 && !asleep) {
                    if (aux.out[4] == 0x21) recovered = patternNow == 1 && dpcd[0x100] == 0x0a && dpcd[0x101] == 0x84 && (regs[kDp3 + kDpMainLink] & kDpLinkOn);
                    else if (aux.out[4] == 7) { eq = recovered && patternNow == 4 && !(trainFails && trainFails--); if (eq) { trainedFor = mhz(); varies = dpcd[0x107] & 0x80; if (anew) ownMhz = mhz(); anew = false; } }
                    else assert(!aux.out[4]);
                }
                return true;
            }
            uint8_t in[16] = {};
            if (where + n <= sizeof dpcd) memcpy(in, dpcd + where, n);
            if (where == 0x240) { const uint8_t sums[7] = {7, 1, 2, 3, 4, 5, uint8_t((noSums ? 0 : 0x20) | (summing && follows() ? 3 : 0))}; memcpy(in, sums, 7); }
            else if (where == 0x202) { in[0] = in[1] = deaf ? 0 : eq ? 0x77 : recovered ? 0x11 : 0; in[2] = eq && !deaf; }
            else if (where == 0x200) { const uint8_t good[8] = {0x41, 0, 0x77, 0x77, 0x81, 1, 0, 0}, lost[8] = {0x41, 0, 0x77, 0x77, 0x80, 0, 0, 0}; memcpy(in, shows() && eq ? good : lost, 8); }
            else if (where == 0x70 || where == 0x170 || where == 0x2006 || where == 0xb0 || where == 0x60) assert(n <= 3);
            else if (where == 0x210) { assert(n == 8); const uint8_t none[8] = {0, 0x80, 0, 0x80, 0, 0x80, 0, 0x80}; memcpy(in, none, 8); }
            else assert(where == 0x100 || where == 0x103 || where == 0x107 || where == 0x10a);
            memcpy(aux.in, in, n);
            aux.in_n = n;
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
    regs.clear(); lines.clear(); aux = {}; now_us = 60000000; frames = 0; idle = false; video = true; panelSlow = silent = stuck = noSums = summing = asleep = sulky = vague = varies = slept = deaf = false; memset(levels, 0, 4); spread = 0; eq = recovered = true; trainFails = patternNow = 0; memset(dpcd, 0, sizeof dpcd); dpcd[0x100] = 0x0a; dpcd[0x101] = 0x84; dpcd[0x10a] = 1;
    for (uint32_t r : {kDispAhb, kDispMdp, kDispAux, kDispLink, kDispLinkBus, kDispPixel}) regs[kDispcc + r] = 0x8000001;
    regs[kDispcc + kDispMdpSource + 4] = 0x100105; regs[kDispcc + kPllL] = 0x34; regs[kDispcc + kPllAlpha] = 0xa800;                      // 337 MHz
    regs[kP + 4] = 0x2301; m = regs[kP + kSourceM] = 0xb7a; n = regs[kP + kSourceN] = 0xc2e4; regs[kP + kSourceD] = 0xb76a;
    regs[kI + kIntfEnable] = 1; regs[kI + kIntfConfig2] = 0x101; regs[kI + kIntfHsync] = 0x49a0008; regs[kI + kIntfVperiod] = 0x1b245c;
    regs[kI + kIntfVstart] = 0xd3fc; regs[kI + kIntfVend] = 0x1b245b; regs[kI + kIntfHdisplay] = 0x4990050;
    regs[kDp3 + kDpMvid] = 0x72c4; regs[kDp3 + kDpNvid] = 0x912a; regs[kDp3 + kDpBoundary] = kUnits60.boundary; regs[kDp3 + kDpUnit] = kUnits60.unit; regs[kDp3 + kDpBoundary2] = kUnits60.boundary2;
    regs[kDpu + kPipes[1] + kPipeSize] = 0x5b80894; regs[kDpu + kPipes[1] + kPipeAddress] = 0x9000;
    regs[kDp3 + kDpMainLink] = kDpLinkOn; regs[kDp3 + kDpReady] = 1; trainedFor = mhz();
    regs[kDp3 + kDpTotal] = 1510u << 16 | 2356; periodNow = regs[kI + kIntfVperiod]; regs[kDpu + kCtls[2] + kCtlIntf] = kCtlScreen | 2; regs[kDpu + kCtls[0] + kCtlIntf] = 2;      // the screen's path is the third; another interface is on it too
    flushes = 0; lazy = picky = named = own = dark = anew = strict = false; ownMhz = mhz(); gFlush = false; regs[kDp3 + kDpSetup] = 0x84577; regs[kDp3 + kDpMisc] = 0x21; dpcd[0x70] = 1; dpcd[0x71] = 3;
    aux.control = 1; gNow = 60; gHaveFound = false;
    found = regs;
}
static void asFound()
{
    for (auto &r : regs) if (r.first != kDp3 + kDpStatus2 && r.first != kDp3 + kDpReady && r.second != found[r.first]) { fprintf(stderr, "%s%llx: %x, was %x\n", lines.c_str(), (unsigned long long)r.first, r.second, found[r.first]); assert(!"left changed"); }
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
        assert(gNap.frames == 2 && gNap.startUs > 15000 && gNap.startUs < 60000);                           // it waited for two frames of the new count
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
    assert(said("60.0 Hz before, 90.0 Hz now: IT RUNS") && said("Surface 90 Hz: 60.0 Hz again") && !said("NOT") && !said("LOST") && !said("FAILED") && now_us - from > 18000000 && now_us - from < 30000000);
    asFound();
    assert(said("at 60 Hz: pixels missing at 0 of") && said("the link trained anew: good; as it was (heard): 0a 84, levels 00 00 00 00, spread 00, eDP 01; first step 11 11") && said("trained anew, the timing may vary: good"));
    assert(said("2 of the sender's words put back") && said("the panel awake") && !said("NO word") && !slept);
    assert(said("part 1: pixels missing at 0 of") && said("part 2: pixels missing at 0 of") && said("0 of 11 differ") && !said("-2 of 11") && !summing && !varies && follows());
    // A link the firmware trained with other levels and with spread: trained with those again, and they are the panel's afterwards.
    begin(); memcpy(levels, "\x05\x05\x06\x06", 4); spread = 0x10; memcpy(dpcd + 0x103, levels, 4); dpcd[0x107] = spread;
    assert(!surface_hz_set(90) && said("levels 05 05 06 06, spread 10") && !said("FAILED") && !memcmp(dpcd + 0x103, levels, 4) && dpcd[0x107] == 0x10 && follows()); asFound();
    // A panel that takes the new timing up only when told that it may vary: the first part has no checksums, the second has.
    begin(); vague = true; assert(!surface_hz_set(90)); { const size_t one = lines.find("part 1: pixels"), two = lines.find("part 2: pixels"); assert(lines.find("-2 of 11", one) < two && lines.find("0 of 11 differ", two) != std::string::npos); } asFound(); assert(follows());
    // No checksums to be had: said so.
    begin(); noSums = true; assert(!surface_hz_set(90) && said("-1 of 11")); asFound();
    // To stay, either way, asked for again, and back.
    for (const int way : {91, 92}) {
        begin(); assert(!surface_hz_tick()); assert(!surface_hz_set(way) && surface_hz_now() == 90 && surface_hz_tick() == 90 && follows() && varies == (way == 92) && mhz() > 320.1 && mhz() < 320.3 && regs[kP + kSourceM] == 4407);
        assert(!surface_hz_set(90) && surface_hz_tick() == 90 && !surface_hz_set(way) && surface_hz_now() == 90 && !surface_hz_set(60) && !surface_hz_tick() && follows() && !varies && !slept); asFound();
    }
    // The try with a sleep before the change, by itself: the panel forgets how it was trained and is told again; back by itself.
    begin(); { const uint64_t at = now_us; assert(!surface_hz_set(93) && slept && said("the panel put to sleep first: idle pattern sent") && said("IT RUNS") && said("after a sleep: pixels missing at 0 of") && now_us - at < 14000000); }
    assert(!said("NOT heard") && surface_hz_now() == 60 && !surface_hz_tick() && follows() && dpcd[0x100] == 0x0a && dpcd[0x101] == 0x84 && dpcd[0x10a] == 1); asFound();
    // A panel whose registers do not say how it was trained: what boot 46 read.
    begin(); dpcd[0x100] = 0; assert(!surface_hz_set(91) && said("as it was (NOT heard, boot 46's): 0a 84, levels 00 00 00 00, spread 00, eDP 01") && surface_hz_now() == 90 && follows() && !surface_hz_set(60)); asFound();
    // Nothing to go back from; not a rate.
    begin(); assert(!surface_hz_set(60) && said("nothing was changed") && surface_hz_set(120) == 1 && surface_hz_set(95) == 1 && surface_hz_set(89) == 1); asFound();
    // A panel that loses the picture at 90 Hz: back at once.
    begin(); panelSlow = true; const uint64_t then = now_us; assert(!surface_hz_set(91) && said("0.0 Hz now: it does not; back") && said("LOST") && now_us - then < 7000000); asFound(); assert(follows());
    // A training that fails: at 90 Hz back at once; on the way back tried again, four times at most.
    begin(); trainFails = 1; assert(!surface_hz_set(91) && said("the link trained anew: FAILED") && said("it does not; back") && surface_hz_now() == 60 && follows()); asFound();
    begin(); trainFails = 4; assert(!surface_hz_set(91) && follows() && said("once more") && !said("WITHOUT the panel's word")); asFound();
    // A panel that never says its lanes are good, and one that gives no word of being awake: the patterns went out all the same and video follows; said.
    begin(); deaf = true; assert(!surface_hz_set(91) && said("WITHOUT the panel's word") && surface_hz_now() == 60 && shows() && patternNow == 0); asFound();
    begin(); sulky = true; assert(!surface_hz_set(91) && said("WITHOUT the panel's word") && surface_hz_now() == 60); asFound();
    // One that does not answer over its side channel at all: not left at 90 Hz; it locks to the patterns by themselves, at 60 Hz again.
    begin(); silent = true; assert(!surface_hz_set(90) && said("gave NO word of being awake") && said("it does not; back") && said("WITHOUT the panel's word") && follows()); asFound();
    // Not begun at all: a slow core clock, a stopped clock, another timing, another divider.
    begin(); regs[kDispcc + kPllL] = 0x20; found = regs; assert(!surface_hz_set(90) && said("too slow for 90 Hz") && !said("trained anew")); asFound();
    begin(); regs[kDispcc + kDispLink] = 0x80000000; assert(!surface_hz_set(90) && said("stands still") && !said("trained anew"));
    begin(); regs[kI + kIntfVperiod] += 1178; assert(!surface_hz_set(90) && said("not as the panel's list has it"));
    begin(); regs[kP + kSourceM]++; assert(!surface_hz_set(90) && said("half as much again"));
    // A clock that never takes the new divider: the rate stays, so it is seen and put back.
    begin(); stuck = true; assert(!surface_hz_set(90) && said("clock NOT taken") && said("it does not; back"));
    // The eleven timings (94), each for about three seconds, then every word as it was. None of them has a frame of another length: the interface's period is not written.
    const auto sums = [](unsigned n) {                             // whether the panel gave its checksums in timing n
        char name[40]; snprintf(name, sizeof name, "timing %u of 11: pixels missing", n);
        const size_t at = lines.find(name), end = lines.find('\n', at);
        assert(at != std::string::npos);
        return lines.substr(at, end - at).find("0 of 11 differ") != std::string::npos;
    };
    // A panel as build 9366261 showed it: its lines at a rate of its own, whatever it is told.
    begin(); own = true;
    { const uint64_t at = now_us; assert(!surface_hz_set(94) && now_us - at > 28000000 && now_us - at < 50000000); }
    asFound(); assert(follows() && !flushes && !gFlush && !said("its path told") && !said("NOT") && !said("FAILED") && !said("LOST") && periodNow == found[kI + kIntfVperiod]);
    assert(said("timing 1 of 11: 213460 kHz of pixels (the link told 1000 thousandths of it), frames of 1510 lines, units 210023 3a 0: link good, 60.0 Hz counted, 60.0 due"));
    assert(said("timing 2 of 11: 213460 kHz of pixels (the link told 1500 thousandths of it), frames of 1510 lines, units 210023 3a 0: link good, 60.0 Hz counted"));
    assert(said("timing 3 of 11: 213460 kHz of pixels (the link told 1000 thousandths of it), frames of 1510 lines, units 210023 3a 0, the ratio measured: link good"));
    assert(said("timing 4 of 11: 219418 kHz of pixels (the link told 1000 thousandths of it), frames of 1510 lines, units 170019 28 0, the timing may vary: link good, 61.0 Hz counted, 61.6 due"));
    assert(said("timing 5 of 11: 220943 kHz of pixels (the link told 1000 thousandths of it), frames of 1510 lines, units 1e0023 38 0, the timing may vary: link good"));
    assert(said("timing 6 of 11: 320190 kHz of pixels (the link told 1000 thousandths of it), frames of 1510 lines, units d001e 20 95003b: link good, 90.0 Hz counted, 90.0 due"));
    assert(said("timing 7 of 11: 320190 kHz of pixels (the link told 667 thousandths of it), frames of 1510 lines, units d001e 20 95003b: link good"));
    assert(said("timing 8 of 11: 320190 kHz of pixels (the link told 1000 thousandths of it), frames of 1510 lines, units d001e 20 95003b, the ratio measured: link good"));
    assert(said("timing 9 of 11: 320190 kHz of pixels (the link told 1000 thousandths of it), frames of 1510 lines, units d001e 20 95003b, the panel asleep before: link good"));
    assert(said("timing 10 of 11: 213460 kHz of pixels (the link told 1000 thousandths of it), frames of 1510 lines, units 210023 3a 0, the panel asleep and the link dark before: link good"));
    assert(said("timing 11 of 11: 320190 kHz of pixels (the link told 1000 thousandths of it), frames of 1510 lines, units d001e 20 95003b, the panel asleep and the link dark before: link good, 90.0 Hz counted"));
    assert(said("the panel (heard): self refresh 01 03, set 00, state 00 00 00; replay 00 00; compression 00 00") && said("the sender's words from 0: 2000001 ") && said("the sender's words from 28: "));
    assert(said("timing 11 of 11: symbols the panel could not read: lanes 8000 8000 8000 8000") && said("back at the firmware's timing: pixels missing at 0 of") && !said("-1 of 11"));
    // That panel makes a picture of everything at its own clock and of 2.8 % more, of nothing faster, and of 90 Hz once it woke to a dark link.
    for (unsigned n = 1; n <= 11; ++n) assert(sums(n) == (n <= 4 || n >= 10));
    // It then kept 90 Hz's rate, and the firmware's timing came back without a second try: slower lines it takes.
    assert(ownMhz > 320 && !said("no checksums at the firmware's timing") && regs[kDp3 + kDpMvid] == 0x72c4 && regs[kDp3 + kDpSetup] == 0x84577 && regs[kDp3 + kDpMisc] == 0x21 && !varies);
    // A panel that goes by what it is told, as the model had it before: no picture of the one lie at 60 Hz's clock nor of the other at 90's.
    begin(); assert(!surface_hz_set(94));
    for (unsigned n = 1; n <= 11; ++n) assert(sums(n) == (n != 2 && n != 7));
    asFound(); assert(follows());
    // A panel that makes no picture of units of two fillings: its checksums say which timings those are.
    begin(); picky = true; assert(!surface_hz_set(94));
    for (unsigned n = 1; n <= 11; ++n) assert(sums(n) == ((n <= 5 && n != 2) || n == 10));
    asFound(); assert(follows());
    // A panel that kept 90 Hz's rate from the last timing and makes no picture of slower lines: no checksums after the plain way back, so back once more with the panel asleep and the link dark.
    begin(); own = strict = true; assert(!surface_hz_set(94) && said("no checksums at the firmware's timing: once more, the panel asleep and the link dark before") && said("back, the panel asleep and the link dark before: idle pattern sent"));
    asFound(); assert(follows() && ownMhz > 213 && ownMhz < 214);
    // A clock that is not the one the timings were worked out for: not begun.
    begin(); regs[kP + kSourceM] += 2; m += 2; regs[kDp3 + kDpMvid] += 20; found = regs;
    assert(!surface_hz_set(94) && said("timings: not done: the firmware's clock or frame is not the one they were worked out for") && !said("timing 1 of 11") && !said("trained anew"));
    for (auto &r : regs) assert(r.first == kDp3 + kDpStatus2 || r.first == kDp3 + kDpReady || r.second == found[r.first]);
    puts("PASS: the built-in screen at 90 Hz: tried and taken back, kept, refused, and given up when the panel does not follow");
}
