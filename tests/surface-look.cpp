// SPDX-License-Identifier: BSD-2-Clause-Patent
// Built by tests/surface-look.sh. The model restarts the machine (the test fails) at what does it on the device: a block read while the
// clock it needs stands still. It also holds what may be written at all: the side channel's registers, and the video unit's clocks and
// power, which must be as they were found at the end.
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

typedef int kern_return_t, wait_result_t;
typedef void *thread_t;
enum { KERN_SUCCESS = 0, kIOMapAnywhere = 1, kIOMapInhibitCache = 2 };
struct Done {};
static uint64_t now_ms;
static std::string lines;
static uint64_t firstAt[4];                                        // the first access of the display block, the panel's controller, the video clock block, the unit
static uint64_t announcedAt;
static unsigned lookSwitch = 3, votes, withdrawn;
static int othersVote;

extern "C" int IOLog(const char *f, ...)
{
    char t[1024]; va_list a; va_start(a, f); const int n = vsnprintf(t, sizeof t, f, a); va_end(a); assert(n < 1000);
    lines += "[" + std::to_string(now_ms) + "] " + t; if (strstr(t, "next:")) announcedAt = now_ms; return 0;
}
static uint64_t micro;
static void IOSleep(unsigned ms) { now_ms += ms; }
static void IODelay(unsigned us) { micro += us; now_ms += micro / 1000; micro %= 1000; }
static uint64_t mach_absolute_time() { return now_ms; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 1000000; }
static void thread_deallocate(thread_t) {}
static thread_t current_thread() { return nullptr; }
[[noreturn]] static void thread_terminate(thread_t) { throw Done(); }
static kern_return_t kernel_thread_start(void (*f)(void *, wait_result_t), void *a, thread_t *) { try { f(a, 0); } catch (Done &) {} return KERN_SUCCESS; }
unsigned surfaceSwitch(const char *n, unsigned otherwise = 0) { return strcmp(n, "peek") ? otherwise : lookSwitch; }
struct IOMemoryMap { uint64_t at; uint64_t getVirtualAddress() { return at; } void release() { delete this; } };
struct IODeviceMemory { uint64_t at; static IODeviceMemory *withRange(uint64_t p, uint64_t) { return new IODeviceMemory{p}; } IOMemoryMap *map(int) { return new IOMemoryMap{at}; } void release() { delete this; } };
extern "C" int surface_level_on(const char *n, unsigned l) { assert(!strcmp(n, "mxc.lvl") && l == 256); ++votes; return 0; }
extern "C" int surface_level_off(const char *n) { assert(!strcmp(n, "mxc.lvl")); if (othersVote) return 1; ++withdrawn; return 0; }

#include "SurfaceLookTables.h"
using namespace surfaceLook;
static std::map<uint64_t, uint32_t> regs;                          // everything not computed below
static bool ahbOurs;                                               // the video clock block's bus clock can be switched from here; on the device it cannot: 8000000 whatever is written (boot 46)
static bool deadPower, deadClock, frozen;                          // the unit's power never comes; its clock never runs; the frames are not counted
static struct { uint32_t status, enables, control, out_n, in_n, in_at, edid_at; bool first; uint8_t out[20], in[20]; } aux;
static uint8_t dpcd[0x3000], edid[256];
static bool panelSilent;
static unsigned questions;

static uint32_t clockWord(uint64_t at) { const uint32_t v = regs[at]; return v & 1 ? v & 0x7fffffffu : v | 0x80000000u; }
static bool ticks(uint64_t at) { return clockWord(at) == (clockWord(at) & 0x7fffffffu) && (clockWord(at) & 1); }
static bool up(uint64_t gdsc) { return !(regs[gdsc] & 1) && !deadPower; }
static void need(bool ok, uint64_t at) { if (!ok) { fprintf(stderr, "%sread or write at %llx: its clock stands still\n", lines.c_str(), (unsigned long long)at); assert(!"the machine restarts"); } }
static void first(unsigned n) { if (!firstAt[n]) { firstAt[n] = now_ms; assert(now_ms >= announcedAt + 5000); } }
static const uint64_t kGccAhb = kGcc + kGccVideoAhb, kUnit = 0x0aa00000;

static void transfer(uint32_t flags)
{
    const uint32_t place = (aux.out[0] & 15u) << 16 | aux.out[1] << 8 | aux.out[2], n = aux.out[3] + 1u;
    ++questions; aux.in_n = 0;
    if (panelSilent) { aux.status |= 1u << 9; return; }
    if (!(flags >> 8 & 1)) { assert(aux.out[0] >> 4 & 1); memcpy(aux.in, dpcd + place, n); aux.in_n = n; }          // registers are read, never written
    else if (aux.out[0] >> 4 & 1) { for (uint32_t k = 0; k < n; ++k) aux.in[k] = edid[(aux.edid_at + k) % 256]; aux.edid_at += n; aux.in_n = n; }
    else { assert(place == 0x50 && n == 1); aux.edid_at = aux.out[4]; }
    aux.status |= 1u << 3;
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p, uint32_t *out, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at >= kGcc && at < kGcc + 0x1f9000) *out = clockWord(at);
    else if (at >= kDispcc && at < kDispcc + 0x10000) *out = regs[at];
    else if (at >= kMdss && at < kDpu + 0x93000) {
        need(ticks(kDispcc + kDispAhb) && ticks(kDispcc + kDispMdp), at); first(0);
        *out = at == kDpu + kIntf + kIntfFrames ? (frozen ? 7 : uint32_t(now_ms * 60 / 1000)) : at == kDpu + kIntf + kIntfLine ? uint32_t(now_ms % 17 * 80) : regs[at];
    } else if (at >= kDp3 && at < kDp3 + 0x2000) {
        need(ticks(kDispcc + kDispAux) && ticks(kDispcc + kDispLink) && ticks(kDispcc + kDispLinkBus), at); first(1);
        const uint32_t r = uint32_t(at - kDp3);
        *out = r == 0x20 ? aux.status | aux.enables : r == 0x230 ? aux.control : r == 0x238 || r == 0x2bc ? 0 : regs[at];
        if (r == 0x234) { if (aux.first) { aux.first = false; *out = 0; } else if (aux.in_at < aux.in_n) { *out = aux.in_at << 16 | uint32_t(aux.in[aux.in_at]) << 8; ++aux.in_at; } else *out = 0xffu << 16; }
    } else if (at >= kVideocc && at < kVideocc + 0x10000) {
        need(ticks(kGccAhb), at); first(2);
        const uint32_t r = uint32_t(at - kVideocc);
        *out = r == kVideoCtlPower + 4 ? uint32_t(up(at - 4)) << 16 : r == kVideoCtlPower || r == kVideoSource + 4 ? regs[at] : clockWord(at);
        if (r == kVideoAhb && !ahbOurs) *out = 0x8000000u;
        if ((r == kVideoCtl || r == kVideoCtlFree) && (deadClock || !up(kVideocc + kVideoCtlPower))) *out |= 0x80000000u;
    } else if (at >= kUnit + kVideoWrapper && at < kUnit + kVideoWrapper + 0x1000) {
        need(ticks(kGccAhb) && up(kVideocc + kVideoCtlPower) && ticks(kVideocc + kVideoCtl) && ticks(kVideocc + kVideoCtlFree) && (!ahbOurs || ticks(kVideocc + kVideoAhb)), at); first(3);
        *out = at == kUnit + kVideoWrapper ? 0x33010002u : 0x55;
    } else { fprintf(stderr, "read of %llx\n", (unsigned long long)at); assert(!"a read of something the look has no business with"); }
    return true;
}
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *p, uint32_t v, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at == kGccAhb || at == kGcc + kGccVideoXo || at == kGcc + kGccVideoAxi0c) { regs[at] = v & 0x7fffffffu; return true; }
    if (at >= kVideocc && at < kVideocc + 0x10000) {
        const uint32_t r = uint32_t(at - kVideocc);
        need(ticks(kGccAhb), at);
        assert((r == kVideoAhb && ahbOurs) || r == kVideoXo || r == kVideoCtlPower || r == kVideoCtlFree || r == kVideoCtl);
        regs[at] = v & 0x7fffffffu; return true;
    }
    assert(at >= kDp3 && at < kDp3 + 0x400);
    switch (at - kDp3) {
    case 0x20: aux.status &= ~(v >> 1 & 0x09249249u); aux.enables = v & 0x24924924u; break;
    case 0x230: aux.control = v; break;
    case 0x234: if (v & 1) { aux.in_at = 0; aux.first = true; } else { if (v >> 31) aux.out_n = 0; aux.out[aux.out_n++] = uint8_t(v >> 8); } break;
    case 0x238: if (v & 1u << 9) transfer(v); break;
    case 0x23c: case 0x240: case 0x24c: break;
    default: assert(!"a write to the panel's controller outside its side channel");
    }
    return true;
}
#include "look.h"

static bool said(const char *t) { return lines.find(t) != std::string::npos; }
static void timing(uint8_t *d, uint32_t khz)
{
    const uint32_t c = khz / 10, w = 2196, hb = 160, h = 1464, vb = 28;
    const uint8_t t[18] = {uint8_t(c), uint8_t(c >> 8), uint8_t(w), uint8_t(hb), uint8_t(w >> 8 << 4 | hb >> 8), uint8_t(h), uint8_t(vb), uint8_t(h >> 8 << 4 | vb >> 8), 48, 32, 3 << 4 | 4, 0, 0, 0, 0, 0, 0, 0x1a};
    memcpy(d, t, 18);
}
static std::map<uint64_t, uint32_t> found;
static void begin()
{
    regs.clear(); lines.clear(); aux = {}; now_ms = 60000; micro = 0; votes = withdrawn = questions = 0; othersVote = 0; deadPower = deadClock = panelSilent = frozen = false; announcedAt = 0; lookSwitch = 3;
    memset(firstAt, 0, sizeof firstAt);
    for (uint32_t r : {kDispAhb, kDispMdp, kDispAux, kDispLink, kDispLinkBus, kDispPixel}) regs[kDispcc + r] = 1;
    regs[kMdss] = 0xc0020000;
    // 2196x1464 in 2356x1492 pixels, two in a clock
    const uint64_t i = kDpu + kIntf; const uint32_t line = 1178;
    regs[i + kIntfEnable] = 1; regs[i + kIntfConfig2] = 1; regs[i + kIntfHsync] = line << 16 | 16; regs[i + kIntfVperiod] = line * 1492; regs[i + kIntfVstart] = line * 10; regs[i + kIntfVend] = line * 1474 - 1;
    regs[i + kIntfHdisplay] = (40 + 1098 - 1) << 16 | 40;
    regs[kDpu + kCtls[0] + kCtlIntf] = 0x20; regs[kDpu + kCtls[0] + kCtlPipes] = 1; regs[kDpu + kPipes[4] + kPipeAddress] = 0xe1000000;
    regs[kDp3 + kDpMvid] = 210915; regs[kDp3 + kDpNvid] = 540000; regs[kDp3 + kDpTotal] = 1492u << 16 | 2356; regs[kDp3 + kDpMainLink] = 1;
    aux.control = 1;
    memset(dpcd, 0, sizeof dpcd); dpcd[0] = 0x14; dpcd[1] = 0x14; dpcd[2] = 0x84; dpcd[0x100] = 0x14; dpcd[0x101] = 4;
    memset(edid, 0, sizeof edid); memset(edid + 1, 0xff, 6); edid[8] = 0x30; edid[9] = 0xe4; edid[18] = 1; edid[19] = 4; edid[12] = 0x12; edid[13] = 0x34;
    timing(edid + 54, 210900); timing(edid + 72, 316360); edid[126] = 1; edid[128] = 2;
    for (int b = 0; b < 2; ++b) { uint8_t s = 0; for (int n = 0; n < 127; ++n) s = uint8_t(s + edid[128 * b + n]); edid[128 * b + 127] = uint8_t(-s); }
    regs[kVideocc + kVideoCtlPower] = 0x0282f001; regs[kVideocc + kVideoAhb] = 1;
}
static void go() { found = regs; surface_look_probe(); }
static void asFound() { for (auto &r : regs) if (r.second != found[r.first]) { fprintf(stderr, "%llx: %x, was %x\n", (unsigned long long)r.first, r.second, found[r.first]); assert(!"left changed"); } }

int main()
{
    // The numbers.
    const Timing t = timing(1178u << 16 | 16, 1178 * 1492, 1178 * 10, 1178 * 1474 - 1, (40 + 1098 - 1) << 16 | 40, 1);
    assert(t.width == 2196 && t.height == 1464 && t.across == 2356 && t.down == 1492 && !timing(0, 1, 1, 1, 1, 0).across && !timing(5 << 16, 1, 9, 1, 1, 0).across);
    assert(refresh(210915, 2356, 1492) / 100 == 600 && !refresh(1, 0, 5) && pixelClock(0x14, 210915, 540000) == 210915 && !pixelClock(0x14, 1, 0));

    // Everything as expected.
    begin(); go();
    assert(said("picture 2196x1464 of 2356x1492; 120 frames in 2000 ms: 60.0 Hz") && said("path 0: top=0 interfaces=20 pipes=1") && said("pipe 4 (at 24000): picture at e1000000"));
    assert(said("if the link's rate is 5.40 Gbit/s: 210915 kHz of pixels, 60.0 Hz") && said("panel's own timing 1: 2196x1464 at 59.9") && said("panel's own timing 2: 2196x1464 at 89.9") && said("panel's registers at 0: 14 14 84"));
    assert(said("panel's second block: kind 2, 0 timings") && !said("12 34"));                                   // and nothing of the block as it is
    assert(said("THE UNIT: version 33010002 (3.301 step 2)") && said("video: seen (0 not read); 7 things") && said("request is taken back") && said("over"));
    assert(firstAt[0] >= 110000 && firstAt[2] >= 205000 && votes == 1 && withdrawn == 1 && aux.control == 1 && regs[kDp3 + kDpMainLink] == 1);
    asFound();
    begin(); othersVote = 1; go(); assert(said("the cameras have it too") && !withdrawn); asFound();

    // One of the two alone, and none.
    begin(); lookSwitch = 1; go(); assert(said("screen:") && !said("video:") && !votes);
    begin(); lookSwitch = 2; go(); assert(!said("screen:") && said("THE UNIT")); asFound();
    begin(); lookSwitch = 4; go(); assert(lines.empty());

    // The display's clocks, the link's clocks, the side channel, the panel: each missing.
    begin(); lookSwitch = 1; regs[kDispcc + kDispMdp] = 0x80000000; go(); assert(said("it is not read") && !firstAt[0]);
    begin(); lookSwitch = 1; regs[kDispcc + kDispLink] = 0x80000000; go(); assert(said("60.0 Hz") && said("its controller is not read") && !firstAt[1]);
    begin(); lookSwitch = 1; aux.control = 0; go(); assert(said("the panel is not asked") && !questions && !aux.control);
    begin(); lookSwitch = 1; panelSilent = true; go(); assert(said("panel's registers at 0: no answer") && said("panel's list, block 0: no answer") && questions <= 12);
    begin(); lookSwitch = 1; frozen = true; go(); assert(said("counts no frames; its line jumped back 11") && said("0 frames in"));
    begin(); lookSwitch = 1; edid[60] ^= 1; go(); assert(said("list: damaged") && !said("second block"));

    // The unit's power or its clock does not come: it is not read, and all is as it was.
    begin(); lookSwitch = 2; deadPower = true; go(); assert(said("does not come up") && !firstAt[3] && said("stopped") && withdrawn == 1); asFound();
    begin(); lookSwitch = 2; deadClock = true; go(); assert(said("it does not run") && !firstAt[3] && said("stopped")); asFound();
    // A clock block whose bus clock can be switched from here, and is off: switched on, and off again.
    ahbOurs = true;
    begin(); lookSwitch = 2; regs[kVideocc + kVideoAhb] = 0x80000000; go(); assert(said("THE UNIT") && said("clock block's bus clock: was 80000000, is 1")); assert(!(regs[kVideocc + kVideoAhb] & 1));
    ahbOurs = false;
    // Already on when it is looked at (some firmware's doing): left on.
    begin(); lookSwitch = 2; for (uint64_t r : {kGccAhb, uint64_t(kGcc + kGccVideoXo), uint64_t(kVideocc + kVideoCtl)}) regs[r] = 1; regs[kVideocc + kVideoCtlPower] = 0x0282f000; go();
    assert(said("THE UNIT")); asFound();
    puts("PASS: looks at the screen and the video unit: the whole way, each clock, answer or supply missing, everything left as found");
}
