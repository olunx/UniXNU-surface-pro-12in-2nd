// SPDX-License-Identifier: BSD-2-Clause-Patent
// Built by tests/surface-dp-show.sh. SurfaceDp.cpp itself, its stages 2 and 3, against a model of what it touches on port 1: the display
// clock block, the DisplayPort controller with its side channel, the PHY as SurfaceUsb3.cpp presents it, and a display behind them.
//
// The model restarts the machine (the test fails) at what does it on the device: a block of the controller read or written while the
// clock it needs stands still (the link block: the link's two clocks; the picture block: the pixel clock). It holds what may be
// written at all: of the clock block only port 1's own registers. And it has the PHY's rule that cost a day on paper: with the PLL
// powered down the PHY's side-channel circuit is down too, and nothing reaches the display until it is set up again.
#include <cassert>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

typedef int kern_return_t, wait_result_t;
typedef void *thread_t;
enum { KERN_SUCCESS = 0, kIOMapAnywhere = 1, kIOMapInhibitCache = 2 };
struct Done {};
static uint64_t now_ms, micro;
static std::string lines;
static uint64_t announcedAt;

extern "C" int IOLog(const char *f, ...)
{
    char t[1400]; va_list a; va_start(a, f); const int n = vsnprintf(t, sizeof t, f, a); va_end(a); assert(n < 1300);
    lines += "[" + std::to_string(now_ms) + "] " + t; if (strstr(t, "next:")) announcedAt = now_ms; return 0;
}
static void IOSleep(unsigned ms) { now_ms += ms; }
static void IODelay(unsigned us) { micro += us; now_ms += micro / 1000; micro %= 1000; }
static void *IOMallocZero(size_t n) { return calloc(1, n); }
static void thread_deallocate(thread_t) {}
static thread_t current_thread() { return nullptr; }
[[noreturn]] static void thread_terminate(thread_t) { throw Done(); }
static kern_return_t kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *) { return KERN_SUCCESS; }
static unsigned stageSwitch = 3, trySwitch;
unsigned surfaceSwitch(const char *n, unsigned otherwise = 0) { return !strcmp(n, "dp") ? stageSwitch : !strcmp(n, "dptry") ? trySwitch : otherwise; }
struct IOMemoryMap { uint64_t at; uint64_t getVirtualAddress() { return at; } void release() { delete this; } };
struct IODeviceMemory { uint64_t at; static IODeviceMemory *withRange(uint64_t p, uint64_t) { return new IODeviceMemory{p}; } IOMemoryMap *map(int) { return new IOMemoryMap{at}; } void release() { delete this; } };

#include "surface_dp_aux.h"
#include "surface_dp_link.h"
#include "surface_dp_sink.h"
extern "C" {
#include "QcomGlink.h"
#include "QcomScm.h"
#include "QcomSmem.h"
int surface_dp_stage, surface_dp_try;
unsigned surface_usb_disk_controller(void) { return 0; }   // the system disk is on port 0
// The message link is not what this test is about: everything sent goes out, nothing comes.
static unsigned acknowledged;
int qcom_glink_send(QcomGlink *, QcomGlinkChannel *, const void *, uint32_t) { ++acknowledged; return QcomGlinkOk; }
int qcom_glink_poll(QcomGlink *) { return 0; }
void qcom_glink_set_rx(QcomGlink *, volatile uint8_t *, uint32_t) {}
void qcom_glink_init(QcomGlink *, QcomGlinkFifo, QcomGlinkFifo, void (*)(void *), void *) {}
QcomGlinkChannel *qcom_glink_channel(QcomGlink *, const char *, uint32_t, uint32_t, uint8_t *, const QcomGlinkClient *, void *, int) { return nullptr; }
int qcom_smem_partition(const QcomSmem *, uint16_t, uint16_t, QcomSmemPartition *) { return -1; }
int qcom_smem_find(const QcomSmem *, const QcomSmemPartition *, uint16_t, uint32_t *, uint32_t *) { return -1; }
int qcom_smem_alloc(const QcomSmem *, const QcomSmemPartition *, uint16_t, uint32_t) { return -1; }
}

// ---- the model ------------------------------------------------------------------------------------------------------------------------
static const uint64_t kClocks = 0x0af00000, kPort0 = 0x0af54000, kPort1 = 0x0af5c000, kBuiltIn = 0x0af6c000;
static std::map<uint64_t, uint32_t> regs;                          // the clock block and the controller, what is not computed
static struct {
    bool taken, powered, channel, pll;                             // DisplayPort has all lanes; the PHY's common part; its side-channel circuit; its PLL and lanes
    unsigned rate, lanes, reversed, swing, emphasis, takes, releases, setups;
} phy;
static struct { uint32_t status, enables, control, out_n, in_n, in_at, edid_at; bool first; uint8_t out[20], in[20]; } aux;
static uint8_t dpcd[0x700], edid[256];
static struct {
    bool deadPll, deaf, quiet;                                     // the PLL never locks; the display never finds the clock; the PLL locks and no status says so
    unsigned fastest = 810;                                        // the fastest rate the cable carries
    unsigned swing = 1;                                            // the drive level the display wants before it finds the clock
    int reports = 1;                                               // which setting the display reports a picture for: 1 one pixel a tick, 2 two, 3 the small one, 0 none, -1 every
    bool trained;                                                  // the display holds the link
    unsigned restarts, pictures, tookDown, panelReads;
    bool panelOff;                                                 // the built-in panel's clocks stand still
    uint32_t killer;                                               // a pattern of the generator at which the display lets the link go
    uint64_t firstLink, firstPicture;                              // when the link block and the picture block were first touched
} model;

static bool said(const char *t) { return lines.find(t) != std::string::npos; }
[[noreturn]] static void fail(const char *why, uint64_t at)
{
    lines += std::string(why) + " (at " + std::to_string(at) + ")\n";
    abort();
}
// A source selector of the clock block: what it is set to, taken over or not.
static uint32_t selected(uint32_t rcg) { return regs[kClocks + rcg + 0x100000] >> 8 & 7; }      // the setting in force is kept beside the written one
static bool sourceRuns(uint32_t rcg, uint32_t phyInput) { const uint32_t s = selected(rcg); return !s || (s == phyInput && phy.pll); }
static bool ticks(uint32_t branch)
{
    if (!(regs[kClocks + branch] & 1)) return false;
    switch (branch) {
    case 0x80b0: case 0x8080: return true;                         // the display's bus clock; the side channel's, from the crystal
    case 0x8070: case 0x8078: return sourceRuns(0x827c, 2);
    case 0x8068: return sourceRuns(0x824c, 4);
    }
    return false;
}
static bool linkBlock() { return ticks(0x8070) && ticks(0x8078); }
static bool sending() { return linkBlock() && (regs[kPort1 + 0x1000] & 1) && phy.pll; }
static unsigned code(unsigned rate) { return rate == 162 ? 0x06 : rate == 270 ? 0x0a : rate == 540 ? 0x14 : 0x1e; }
// The link as the display sees it now.
static bool linkFits() { return sending() && dpcd[0x100] == code(phy.rate) && (dpcd[0x101] & 0x1f) == phy.lanes && phy.rate <= model.fastest; }
static void status(uint8_t out[6])
{
    const uint32_t state = linkBlock() ? regs[kPort1 + 0x1004] : 0;
    const unsigned pattern = dpcd[0x102] & 0x0f, lanes = dpcd[0x101] & 0x1f;
    const bool level = !model.deaf && phy.swing >= model.swing && (dpcd[0x103] & 3) == phy.swing;
    if (model.killer && state == 0x80 && regs[kPort1 + 0x2060] == model.killer) model.trained = false;
    memset(out, 0, 6);
    bool clock = false, symbols = false;
    if (linkFits() && level) {
        if (pattern == 1 && (state & 1)) clock = true;
        if (pattern == 7 && (state & 8)) clock = symbols = true;   // pattern 4: this display knows it
        if (pattern == 0 && model.trained) clock = symbols = true;
    }
    if (pattern == 7 && symbols) model.trained = true;
    if (!linkFits()) model.trained = false;
    for (unsigned n = 0; n < lanes && n < 4; ++n) out[n >> 1] |= (clock ? 1 : 0) << (4 * (n & 1)) | (symbols ? 6 : 0) << (4 * (n & 1));
    if (symbols) out[2] = 1;
    if (!clock) out[4] = out[5] = (uint8_t)(model.swing | model.swing << 4);     // what it asks for on every lane
    // A picture: the controller says it sends one, and it is the setting this display takes.
    const bool wide = regs[kPort1 + 0x2014] & 0x10, small = (regs[kPort1 + 0x1028] & 0xffff) < 3840;
    const int setting = small ? 3 : wide ? 2 : 1;
    if (model.trained && pattern == 0 && state == 0x80 && ticks(0x8068) && regs[kPort1 + 0x2010] == 1 && (model.reports == setting || model.reports < 0)) out[3] = 1;
}
static void transfer(uint32_t flags)
{
    const uint32_t place = (aux.out[0] & 15u) << 16 | aux.out[1] << 8 | aux.out[2], n = aux.out[3] + 1u;
    const bool reading = aux.out[0] >> 4 & 1;
    aux.in_n = 0;
    if (!phy.channel || !(aux.control & 1)) { aux.status |= SURFACE_DP_AUX_TIMEOUT; return; }       // nothing reaches the display
    if (!(flags >> 8 & 1)) {
        if (reading && place + n > sizeof(dpcd)) { memset(aux.in, 0, n); aux.in_n = n; aux.status |= SURFACE_DP_AUX_DONE; return; }      // its longer lists: nothing in them here
        assert(place + n <= sizeof(dpcd));
        if (reading) {
            if (place == 0x202) { assert(n == 6); status(aux.in); }
            else {
                if (dpcd[0x270] & 1) {                             // its sums of a frame: here simply the pattern's number and the generator's limits
                    const uint32_t pattern = regs[kPort1 + 0x2060], limits = regs[kPort1 + 0x2068];
                    dpcd[0x246] = uint8_t(0x20 | (++dpcd[0x24f] & 15));
                    dpcd[0x240] = uint8_t(pattern); dpcd[0x241] = uint8_t(pattern >> 8); dpcd[0x242] = uint8_t(limits >> 8); dpcd[0x243] = uint8_t(limits >> 16);
                } else dpcd[0x246] = 0x20;
                memcpy(aux.in, dpcd + place, n);
            }
            aux.in_n = n;
        } else {
            assert(place == 0x600 || (place >= 0x100 && place + n <= 0x10b) || (place == 0x270 && n == 1));   // what a source writes for a link, and the switch of the display's sums
            memcpy(dpcd + place, aux.out + 4, n);
        }
    } else if (reading) { for (uint32_t k = 0; k < n; ++k) aux.in[k] = edid[(aux.edid_at + k) % 256]; aux.edid_at += n; aux.in_n = n; }
    else { assert(place == 0x50 && n == 1); aux.edid_at = aux.out[4]; }
    aux.status |= SURFACE_DP_AUX_DONE;
}
static void need(bool ok, const char *what, uint64_t at)
{
    if (ok) return;
    ++model.restarts;
    fail(what, at);
}
static void touch(uint64_t at)                                     // port 1's controller: which clock a block needs
{
    const uint32_t r = uint32_t(at - kPort1);
    need(ticks(0x80b0) && ticks(0x8080), "the controller touched with its side channel's clock off: the machine restarts", at);
    if (r >= 0x1000 && r < 0x2000) {
        need(linkBlock(), "the controller's link block touched with the link's clocks off: the machine restarts", at);
        if (!model.firstLink) model.firstLink = now_ms;
    }
    if (r >= 0x2000) {
        need(linkBlock() && ticks(0x8068), "the controller's picture block touched with the pixel clock off: the machine restarts", at);
        if (!model.firstPicture) model.firstPicture = now_ms;
    }
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p, uint32_t *out, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at >= kClocks && at < kClocks + 0x10000) {
        const uint32_t r = uint32_t(at - kClocks);
        *out = regs[at];
        if (r == 0x80b0 || r == 0x8080 || r == 0x8070 || r == 0x8078 || r == 0x8068) *out = (*out & 1) | (ticks(r) ? 0 : 0x80000000u);
        else if (r == 0x8064 || r == 0x804c || r == 0x8054 || r == 0x805c) *out = 0x80000000u;      // port 0's: off
        else if (r == 0x80a8 || r == 0x80a0 || r == 0x80a4 || r == 0x809c) *out = model.panelOff ? 0x80000000u : 1;   // the built-in panel's: they run
        return true;
    }
    if (at >= kBuiltIn && at < kBuiltIn + 0x3000) {                // the built-in panel's controller: read while its clocks run, and no other way
        need(!model.panelOff, "the built-in panel's controller read with its clocks off: the machine restarts", at);
        ++model.panelReads;
        *out = 0x5a000000u | uint32_t(at - kBuiltIn);
        return true;
    }
    if (at >= kPort1 && at < kPort1 + 0x3000) {
        const uint32_t r = uint32_t(at - kPort1);
        touch(at);
        *out = r == 0 ? 0x10020003u : r == 0x20 ? aux.status | aux.enables : r == 0x230 ? aux.control : r == 0x238 || r == 0x2bc ? 0 : regs[at];
        if (r == 0x234) { if (aux.first) { aux.first = false; *out = 0; } else if (aux.in_at < aux.in_n) { *out = aux.in_at << 16 | uint32_t(aux.in[aux.in_at]) << 8; ++aux.in_at; } else *out = 0xffu << 16; }
        if (r == 0x1040) {                                         // what the controller says it sends
            const uint32_t state = regs[kPort1 + 0x1004];
            *out = !sending() ? 0 : (state & 15) << 3 | (state == 0x80 && ticks(0x8068) && regs[kPort1 + 0x2010] == 1 && regs[kPort1 + 0x2000] == 1 ? 1 : 0);
        }
        return true;
    }
    fail("a read of something the external display has no business with", at);
}
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *p, uint32_t v, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at >= kClocks && at < kClocks + 0x10000) {
        const uint32_t r = uint32_t(at - kClocks);
        // Port 1's own and nothing else: the side channel's clock and source, the link's, the pixel clock's with its divider.
        const bool own = r == 0x8080 || r == 0x8298 || r == 0x829c || r == 0x8070 || r == 0x8078 || r == 0x8068 || r == 0x827c || r == 0x8280 || (r >= 0x824c && r <= 0x825c);
        if (!own) fail("a write to the display clock block outside port 1's registers", at);
        regs[at] = v & 0x7fffffffu;
        if ((r == 0x827c || r == 0x824c || r == 0x8298) && (v & 1)) {                               // take the setting over: only with a source that runs
            const uint32_t wanted = regs[at + 4] >> 8 & 7;
            const bool runs = !wanted || (phy.pll && wanted == (r == 0x827c ? 2u : r == 0x824c ? 4u : 9u));
            if (runs) { regs[at + 0x100000] = regs[at + 4]; regs[at] &= ~1u; }
        }
        return true;
    }
    if (at >= kBuiltIn && at < kBuiltIn + 0x3000) fail("a write to the built-in panel's controller", at);
    if (at < kPort1 || at >= kPort1 + 0x3000) fail("a write to something the external display has no business with", at);
    const uint32_t r = uint32_t(at - kPort1);
    touch(at);
    switch (r) {
    case 0x10:
        if (v & 1) {                                               // the controller's reset: its link and picture blocks and its side channel start anew
            for (auto &e : regs) if (e.first >= kPort1 + 0x1000 && e.first < kPort1 + 0x3000) e.second = 0;
            aux.control = 0;
        }
        return true;
    case 0x14: return true;
    case 0x20: aux.status &= ~(v >> 1 & 0x09249249u); if ((v & 0x24924924u) != aux.enables) fail("an interrupt enable of the controller changed", at); return true;
    case 0x24: if (v & 0x24924924u) fail("an interrupt enable of the controller set", at); return true;
    case 0x230: aux.control = v; return true;
    case 0x234: if (v & 1) { aux.in_at = 0; aux.first = true; } else { if (v >> 31) aux.out_n = 0; aux.out[aux.out_n++] = uint8_t(v >> 8); } return true;
    case 0x238: if (v & 1u << 9) transfer(v); return true;
    case 0x23c: case 0x240: case 0x24c: return true;
    }
    if (r < 0x1000) fail("a write to the controller's first block outside its reset and side channel", at);
    if (r == 0x1004 && v == 0x80) {
        // The picture is sent: by now training is over, and the stream is described in full.
        assert(!(dpcd[0x102] & 0x0f) && regs[kPort1 + 0x1010] && regs[kPort1 + 0x1018] > 0x4000 && regs[kPort1 + 0x104c] >= 31 && regs[kPort1 + 0x1030]);
        assert(regs[kPort1 + 0x2060] == 0x100 && regs[kPort1 + 0x2064] == 5 && regs[kPort1 + 0x2000] == 1 && regs[kPort1 + 0x2010] == 1 && regs[kPort1 + 0x1038] == 0xe4);
        ++model.pictures;
    }
    if (r == 0x1000 && (regs[at] & 1) && !(v & 1)) ++model.tookDown;
    regs[at] = v;
    return true;
}

// The PHY as SurfaceUsb3.cpp presents it to SurfaceDp.cpp.
extern "C" {
void surface_usb3_dp_describe(unsigned, const char *) {}
void surface_usb3_dp_take(unsigned n) { assert(n == 1); phy.taken = true; phy.powered = false; phy.channel = phy.pll = false; ++phy.takes; }
int surface_usb3_dp_aux(unsigned n, unsigned reversed, unsigned lanes, unsigned *cold)
{
    assert(n == 1 && (lanes == 2 || lanes == 4));
    *cold = !phy.powered;
    if (*cold) { assert(lanes != 4 || phy.taken || surface_dp_stage < 3); phy.reversed = reversed; }
    phy.powered = phy.channel = true;
    ++phy.setups;
    return 0;
}
void surface_usb3_dp_off(unsigned n) { assert(n == 1); if (phy.taken) ++phy.releases; phy.taken = phy.channel = phy.pll = false; }
int surface_usb3_dp_lanes(unsigned n, unsigned reversed, unsigned lanes, unsigned rate, uint32_t seen[5])
{
    assert(n == 1 && phy.taken && phy.powered && reversed == phy.reversed && lanes == 4 && !phy.pll);
    assert(!ticks(0x8070) && !ticks(0x8078) && !ticks(0x8068));    // the PLL is not changed under clocks that run from it
    seen[0] = seen[1] = seen[2] = seen[3] = seen[4] = 0;
    phy.channel = true;                                            // its power word switches the side channel on with the rest
    phy.rate = rate; phy.lanes = lanes; phy.swing = phy.emphasis = 0;
    if (model.deadPll) return 213;                                 // a status did not come; the sequence was run all the same
    if (model.quiet) { phy.pll = true; return 214; }               // the PLL runs and its status is not where it is looked for
    phy.pll = true;
    seen[0] = 1; seen[1] = 3; seen[2] = 3;
    return 0;
}
int surface_usb3_dp_levels(unsigned n, unsigned rate, unsigned swing, unsigned emphasis)
{
    assert(n == 1 && phy.taken && rate == phy.rate);
    if (swing + emphasis > 3) return 2;
    phy.swing = swing; phy.emphasis = emphasis;
    return 0;
}
void surface_usb3_dp_lanes_off(unsigned n)
{
    assert(n == 1);
    assert(!ticks(0x8070) && !ticks(0x8078) && !ticks(0x8068));    // the clocks that run from the PLL are switched off first
    phy.pll = phy.channel = false;
}
uint32_t surface_usb3_dp_pixel_source(unsigned rate) { return rate == 162 ? 810000 : rate == 270 || rate == 540 || rate == 810 ? 1350000 : 0; }
}

#include "dp.h"

static void timing(uint8_t *d, uint32_t khz, unsigned w, unsigned hb, unsigned h, unsigned vb, unsigned hf, unsigned hs, unsigned vf, unsigned vs, uint8_t flags)
{
    d[0] = uint8_t(khz / 10); d[1] = uint8_t(khz / 10 >> 8);
    d[2] = uint8_t(w); d[3] = uint8_t(hb); d[4] = uint8_t((w >> 8) << 4 | hb >> 8);
    d[5] = uint8_t(h); d[6] = uint8_t(vb); d[7] = uint8_t((h >> 8) << 4 | vb >> 8);
    d[8] = uint8_t(hf); d[9] = uint8_t(hs); d[10] = uint8_t((vf & 15) << 4 | (vs & 15));
    d[11] = uint8_t((hf >> 8) << 6 | (hs >> 8) << 4 | (vf >> 4) << 2 | vs >> 4);
    d[12] = 0x58; d[13] = 0x2c; d[14] = 0x21; d[17] = flags;
}
static void sum(uint8_t *b) { uint8_t s = 0; for (unsigned n = 0; n < 127; ++n) s = uint8_t(s + b[n]); b[127] = uint8_t(0 - s); }

// A start with the owner's display plugged into port 1: 3840 x 2160 at 59.998 Hz, four lanes, the plug reversed, pin assignment C.
static void begin(unsigned lanesUse = SURFACE_TYPEC_DP4)
{
    regs.clear(); lines.clear(); aux = {}; phy = {}; model = {}; now_ms = 60000; micro = announcedAt = 0; acknowledged = 0;
    memset(dpcd, 0, sizeof dpcd); memset(edid, 0, sizeof edid);
    aux.enables = 1u << 5;                                         // somebody's enable: to be left as it is
    regs[kClocks + 0x80b0] = 1;                                    // the display's bus clock runs; every clock of port 1 is off, as the firmware leaves it
    const uint8_t abilities[16] = {0x14, 0x14, 0xc4, 0x83, 0x01, 0, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    memcpy(dpcd, abilities, 16);
    static const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memcpy(edid, header, 8);
    edid[8] = 0x06; edid[9] = 0x10; edid[18] = 1; edid[19] = 4; edid[21] = 60; edid[22] = 34; edid[126] = 1;
    timing(edid + 54, 529190, 3840, 80, 2160, 90, 8, 32, 12, 8, 0x1a);
    sum(edid);
    edid[128] = 2; edid[129] = 3; edid[130] = 4;                   // a CTA block with one more picture in detail: 2560 x 1440 at 60 Hz
    timing(edid + 132, 241500, 2560, 160, 1440, 41, 48, 32, 3, 5, 0x1a);
    sum(edid + 128);
    if (!g) g = static_cast<Dp *>(calloc(1, sizeof(Dp)));
    else memset(static_cast<void *>(g), 0, sizeof(Dp));
    g->dispcc.at = reinterpret_cast<volatile uint8_t *>(kClocks);
    g->controller[0].at = reinterpret_cast<volatile uint8_t *>(kPort0);
    g->controller[1].at = reinterpret_cast<volatile uint8_t *>(kPort1);
    g->panel.at = reinterpret_cast<volatile uint8_t *>(kBuiltIn);
    g->walked = 0x1f;                                              // as the thread sets it: every kind of step has run on the device
    surface_dp_probe();
    Port &p = g->port[1];
    p.report = {1, SURFACE_TYPEC_REVERSED, uint8_t(lanesUse), 1, 'C', 1, 0, 0xff01};
    p.reported = p.waiting = true;
    p.reports = 1;
}
static void unplug()
{
    Port &p = g->port[1];
    p.report = {1, SURFACE_TYPEC_NO_PLUG, SURFACE_TYPEC_NOTHING, 0, 0, 0, 0, 0};
    p.waiting = true;
    handle(1, true);
}
// Everything of stage 3 is off: no clock of the link or the picture, the PLL, and the controller sends nothing.
static void allOff(bool released)
{
    Port &p = g->port[1];
    assert(!(regs[kClocks + 0x8070] & 1) && !(regs[kClocks + 0x8078] & 1) && !(regs[kClocks + 0x8068] & 1) && !phy.pll);
    assert(!p.lanes && !p.linkClocks && !p.pixelClock && !p.lit);
    if (released) assert(!phy.taken && phy.takes == phy.releases);
    assert(aux.enables == 1u << 5 && !model.restarts);
}

static void told(int) { fputs(lines.c_str(), stderr); }                 // a failed assertion: the log up to it

int main()
{
    signal(SIGABRT, told);
    // 1. The display reports a picture for the first setting: the preferred picture, one pixel a tick, on four lanes at 5.4 Gbit/s
    //    after it asked for more drive once. It stays.
    begin();
    handle(1, true);
    {
        Port &p = g->port[1];
        assert(acknowledged == 1 && p.asked && p.known && p.pictures == 2 && p.picture[0].pixel_khz == 529190 && p.picture[1].width == 2560);
        assert(phy.takes == 1 && phy.reversed == 1 && p.lit && p.lanes && p.linkClocks && p.pixelClock && p.rate == 540 && p.width == 4 && model.pictures == 1);
        assert(said("setting 1 of 3") && said("setting 1 stays: the display receives a picture") && !said("setting 2 of 3") && said("it also names 2560 x 1440"));
        assert(said("try 1, 4 lanes at 5.40 Gbit/s: trained; drive level 1, emphasis 0, second pattern 4"));
        // The link's clock from port 1's PHY, undivided; the pixel clock 529190 kHz out of 1350 MHz through the divider.
        assert((regs[kClocks + 0x8280] & 0x71f) == (2u << 8 | 1) && (regs[kClocks + 0x8250] & 0x3700) == (4u << 8 | 0x2000));
        const uint32_t m = regs[kClocks + 0x8254], n = (~regs[kClocks + 0x8258] & 0xffff) + m;
        assert(m && n > m && 1350000.0 * m / n > 529189 && 1350000.0 * m / n < 529191);
        // What the display was told, and what the controller was set to: four lanes with enhanced framing, the picture's timing, Linux's
        // own numbers for its pacing, the picture block not on the wide path.
        assert(dpcd[0x600] == 1 && dpcd[0x100] == 0x14 && dpcd[0x101] == 0x84 && dpcd[0x107] == 0x10 && dpcd[0x108] == 1 && dpcd[0x102] == 0 && (dpcd[0x103] & 3) == 1);
        assert(regs[kPort1 + 0x1008] == (2u << 13 | 0x107 | 3u << 4 | 0x40) && regs[kPort1 + 0x101c] == (2250u << 16 | 3920) && regs[kPort1 + 0x1028] == (2160u << 16 | 3840));
        assert(regs[kPort1 + 0x104c] == 0x21 && regs[kPort1 + 0x1030] == 0x00110019 && regs[kPort1 + 0x1034] == 0 && !(regs[kPort1 + 0x2014] & 0x10) && said("(Linux's numbers)"));
        assert((regs[kPort1 + 0x1000] & (3u << 23 | 1u << 25 | 1)) == (3u << 23 | 1u << 25 | 1) && (regs[kPort1 + 0x102c] & 0xe1) == 0x21);
        assert((double)regs[kPort1 + 0x1010] / regs[kPort1 + 0x1018] > 0.97998 && (double)regs[kPort1 + 0x1010] / regs[kPort1 + 0x1018] < 0.97999);
        // What is in the picture: the nine patterns with the display's sums of each, the three guesses taken back, the display's sums
        // switched off again, one colour left; the built-in panel's controller read (64 words) and not written.
        assert(said("pattern 100: the display's sums red 0100") && said("pattern 80: the display's sums red 0080") && !said("pattern 1:") && !said("LOST the link"));
        assert(said("main link without the update mode") && said("the word after the transfer unit 1:") && said("setup with bit 19") && said("the built-in panel's controller, link block at 40:") && model.panelReads == 64);
        assert(said("generator switched off, its timing on 0:") && regs[kPort1 + 0x2000] == 1 && regs[kPort1 + 0x2010] == 1 && regs[kPort1 + 0x1050] == 0);
        assert((dpcd[0x270] & 1) && regs[kPort1 + 0x2060] == 0x100 && regs[kPort1 + 0x2070] == 0x00ffffff && said("the display's own sums of a frame: it has them") && said("the display's registers at 2210:"));
        // The picture came at once: no step waits any more, and the first pattern was held twelve seconds with a look each second.
        assert(model.firstPicture - 60000 < 1500 && g->port[1].watched == 0);
        // The first run through waited at every new kind of step until its line was on the disk.
        assert(model.firstLink && model.firstPicture && g->walked == 31);
        // A report that changes nothing leaves the picture alone; the plug pulled takes everything down and gives the lanes back.
        p.waiting = true;
        handle(1, true);
        assert(p.lit && model.pictures == 1 && phy.takes == 1);
        unplug();
        assert(!p.asked && said("the display is gone") && model.tookDown == 1);
        allOff(true);
    }

    // 2. A display that reports a picture only with two pixels a tick: the first setting is shown four seconds and taken down, the PHY's
    //    side channel is set up again (without it the display could not be woken for the second), the second stays.
    begin();
    model.reports = 2;
    {
        const uint64_t from = now_ms;
        handle(1, true);
        Port &p = g->port[1];
        assert(p.lit && model.pictures == 2 && said("setting 2 stays: the display receives a picture") && !said("setting 3 of 3") && phy.setups == 2);
        assert((regs[kPort1 + 0x2014] & 0x10) && now_ms - from >= 4000);
        const uint32_t m = regs[kClocks + 0x8254], n = (~regs[kClocks + 0x8258] & 0xffff) + m;
        assert(1350000.0 * m / n > 264594 && 1350000.0 * m / n < 264596);
        assert((double)regs[kPort1 + 0x1010] / regs[kPort1 + 0x1018] > 0.97998 && (double)regs[kPort1 + 0x1010] / regs[kPort1 + 0x1018] < 0.97999);
        unplug();
        allOff(true);
    }

    //    With the built-in panel's clocks off its controller is not read.
    begin();
    model.panelOff = true;
    handle(1, true);
    assert(g->port[1].lit && !model.panelReads && said("the built-in panel's controller is not read") && said("pattern 100:"));
    unplug();
    allOff(true);

    //    A pattern at which the display lets the link go: said, the round ends there, the picture is set up again and the second
    //    round is run on it.
    begin();
    model.killer = 0x008;
    handle(1, true);
    assert(g->port[1].lit && said("the display has LOST the link (pattern 8)") && !said("pattern 10:") && said("the picture is set up again") && said("setup with bit 19") && model.pictures == 2);
    assert(regs[kPort1 + 0x2060] == 0x100 && regs[kPort1 + 0x1004] == 0x80);
    unplug();
    allOff(true);

    // 3. Only the small picture: the largest the display names that Linux's numbers exist for, 2560 x 1440.
    begin();
    model.reports = 3;
    handle(1, true);
    assert(g->port[1].lit && model.pictures == 3 && said("setting 3 stays") && regs[kPort1 + 0x1028] == (1440u << 16 | 2560) && regs[kPort1 + 0x104c] == 0x34 && regs[kPort1 + 0x1034] == 0x00270023);
    unplug();
    allOff(true);

    // 4. A display that reports nothing (it need not keep that bit): after the three, the first is set up again and left.
    begin();
    model.reports = 0;
    handle(1, true);
    assert(g->port[1].lit && model.pictures == 4 && said("for none of the three: the first is set up again and left") && regs[kPort1 + 0x1028] == (2160u << 16 | 3840) && !(regs[kPort1 + 0x2014] & 0x10));
    assert(regs[kPort1 + 0x1004] == 0x80);
    unplug();
    allOff(true);

    // 5. One setting asked for (kern.surface_dp_try=2): that one alone, left whatever the display says. Changed to 3 while it runs:
    //    taken down and set up again from the start, as the thread does it.
    begin();
    model.reports = 0;
    surface_dp_try = 2;
    handle(1, true);
    assert(g->port[1].lit && model.pictures == 1 && said("setting 2 of 3, the one asked for") && said("stays as asked") && (regs[kPort1 + 0x2014] & 0x10) && !said("setting 1 of 3"));
    surface_dp_try = 3;
    {
        Port &p = g->port[1];
        down(1, false);
        surface_usb3_dp_off(1);
        p.asked = p.known = false;
        handle(1, false);
        assert(p.lit && model.pictures == 2 && said("setting 3 of 3, the one asked for") && regs[kPort1 + 0x1028] == (1440u << 16 | 2560) && phy.takes == 2);
    }
    unplug();
    allOff(true);
    surface_dp_try = 0;

    // 6. A cable that carries 2.7 Gbit/s and no more: at 5.4 the display does not find the clock, and what is left cannot carry the
    //    preferred picture; the small one comes up on the slower link.
    begin();
    model.reports = -1;
    model.fastest = 270;
    handle(1, true);
    {
        Port &p = g->port[1];
        assert(said("try 1, 4 lanes at 5.40 Gbit/s: the display did not find the clock") && said("what is left (4 lanes at 2.70 Gbit/s) cannot carry this picture"));
        assert(p.lit && p.rate == 270 && p.width == 4 && said("setting 3 stays") && said("try 2, 4 lanes at 2.70 Gbit/s: trained") && dpcd[0x100] == 0x0a);
        assert(regs[kPort1 + 0x104c] == 0x34 && regs[kPort1 + 0x1030] == 0x001c0024 && regs[kPort1 + 0x1034] == 0x00450047);
    }
    unplug();
    allOff(true);

    // 7. The PLL does not lock: a status that did not come is said, and what ends the try is the display clock block not taking the
    //    PLL's clock. Nothing of the controller's link is touched, everything is off, the display stays asked.
    begin();
    model.deadPll = true;
    handle(1, true);
    assert(!g->port[1].lit && said("a status did NOT come (step 213)") && said("NOT taken over (the PLL's clock does not arrive)") && !model.firstLink && !model.pictures && g->port[1].asked);
    allOff(false);
    unplug();
    allOff(true);
    //    The PLL locks and its status registers are not where they are looked for: said, and the picture comes all the same.
    begin();
    model.quiet = true;
    handle(1, true);
    assert(g->port[1].lit && said("a status did NOT come (step 214)") && said("setting 1 stays: the display receives a picture"));
    unplug();
    allOff(true);

    // 8. A display that never finds the clock, whatever the drive: every rate is tried with the drive raised to the top, down to the one
    //    that cannot carry even the small picture, and that is the end of it.
    begin();
    model.deaf = true;
    model.swing = 3;
    handle(1, true);
    assert(!g->port[1].lit && !model.pictures && said("try 2, 4 lanes at 2.70 Gbit/s: the display did not find the clock; drive level 3, emphasis 0"));
    assert(said("what is left (4 lanes at 1.62 Gbit/s) cannot carry this picture") && said("for none of the three") && g->port[1].asked);
    allOff(false);
    unplug();
    allOff(true);

    // 9. A dock: two lanes for the display, two for USB 3. Asked as in stage 2; no picture, and the PHY is not taken from USB 3.
    begin(SURFACE_TYPEC_USB3_DP2);
    handle(1, true);
    assert(g->port[1].asked && g->port[1].known && !phy.takes && !g->port[1].lit && said("a picture on shared lanes is not written yet") && !model.firstLink);
    unplug();
    allOff(true);

    // 10. Stage 2 as it was: the display is asked, nothing more; no picture is collected, no lane is taken.
    stageSwitch = 2;
    begin();
    handle(1, true);
    assert(surface_dp_stage == 2 && g->port[1].asked && !phy.takes && !g->port[1].pictures && !model.firstLink && !said("setting"));
    unplug();
    allOff(true);
    stageSwitch = 9;                                               // more than there is: the last stage written
    begin();
    assert(surface_dp_stage == 3);

    // 11. The disk's port is never touched: a display on port 0 is reported and left.
    {
        Port &p = g->port[0];
        p.report = {0, SURFACE_TYPEC_NORMAL, SURFACE_TYPEC_DP4, 1, 'C', 1, 0, 0xff01};
        p.reported = p.waiting = true;
        handle(0, true);
        assert(!p.asked && said("it carries the system disk") && !phy.takes);
    }
    puts("PASS: external display stage 3 against a model: three settings, fallback to a slower link, a dead PLL, take-down, what is never touched");
    return 0;
}
