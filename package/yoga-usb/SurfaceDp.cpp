// SPDX-License-Identifier: BSD-2-Clause-Patent
// An external display on a USB-C port of the Surface Pro 12-inch 2nd Edition: the first three of four stages (branch optim, 2026-12-24;
// the third 2026-12-31).
//
//   1  Listen. The ports are run by the power firmware on the SoC's control processor. This opens the message link to it, switches
//      its reports on and acknowledges each: which way round a plug is, and whether the lanes carry USB 3, DisplayPort or both
//      (surface_typec.h). Every report is logged. Nothing of the display hardware is written.
//   2  Ask the display. When a port reports a display, DisplayPort's side channel is brought up on that port (its clock, the PHY's
//      side-channel circuit, the controller's channel) and the display's abilities and identity are read and logged
//      (surface_dp_aux.h, surface_dp_sink.h). The lanes stay off: no picture yet.
//   3  The lanes. For a display on all four lanes: the PHY's PLL and lane drivers, the link's clock, link training, the pixel clock,
//      and the controller's own test picture (a chequered pattern) in the display's preferred size. The picture is the controller's:
//      macOS knows nothing of it. Up to three settings are tried one after the other until the display says that it sees a picture
//      (below, "stage 3"). Written without the machine at hand: every step says in the log what it is about to do and what came of it.
//      A display that shares the lanes with USB 3 (two lanes each, most docks) is asked as in stage 2 and gets no picture yet.
//      Build c1fcf88 on the device (2026-12-31): the PLL locks, the link trains at once, the controller sends, and the Apple Studio
//      Display reports that it receives a picture and is in step with it, for the first two settings; its screen stays dark. So what
//      is looked at now is the picture's content ("what is in the picture", below).
//   4  (not written) A second picture from the display processor, and macOS told of a second display.
//
// surface-dp=N (or dp:N in surface-on) chooses how far it goes at the start, 0 is off and nothing here runs;
// sudo sysctl kern.surface_dp=N changes it while the system runs (below 2: reports are still logged and acknowledged, no display is asked).
// surface-dptry=N or sudo sysctl kern.surface_dp_try=N: 0 the three settings in turn, 1 to 3 that one alone (it is set up again at once).
//
// What is not touched, ever: the port the system disk is on (its PHY carries the disk); the built-in panel's controller, clocks and
// interrupt enables (the two controllers here are the USB-C ports' own, mdss_dp0 and mdss_dp1 of Linux glymur.dtsi; the panel is on
// mdss_dp3; since 2026-12-31 that one's settings are read, once for each picture and while its clocks run, to lay them beside ours:
// read and never written); the USB controller of the port. Of the display clock block only the port's own registers are written: its side-channel,
// link and pixel clocks and their sources. No interrupt of the controller is enabled; everything is asked for.
//
// Polled on one thread, a tenth of a second apart, no interrupts. Addresses: Linux glymur.dtsi (mdss_dp0/1, dispcc, ipcc, the
// control processor's glink-edge with remote-pid 19) and glymur-ipcc.h; clock offsets: dispcc-glymur.c. The order of the steps after
// Linux's drivers/gpu/drm/msm/dp and the OPPO Pad Mini port's Opd2515Dp.cpp (BSD-2-Clause-Patent), which runs the same controller
// family polled. The message link is UniXNU-sheng's QcomGlink and QcomSmem, as SurfaceAudio.cpp uses them for the audio processor.
#include "SurfaceSwitch.h"
#include "SurfaceUsb3.h"
#include "SurfaceDpTu.h"
#include "surface_dp_aux.h"
#include "surface_dp_link.h"
#include "surface_dp_sink.h"
#include "surface_typec.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <string.h>

extern "C" {
#include "QcomGlink.h"
#include "QcomScm.h"
#include "QcomSmem.h"
#pragma clang diagnostic ignored "-Wformat-security"
// The words of the log lines stay out of the kernel's constant text, which is short of room (SurfaceAudio.cpp tells why).
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] __attribute__((section("__DATA,__data"))) = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)
bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t val, uint64_t *fault_esr);
unsigned surface_usb_disk_controller(void);                // YogaUsbTransport.cpp: the system disk's port, or 2 while it is not known
extern int surface_dp_stage;                               // surface_optim_ctl.c: kern.surface_dp
extern int surface_dp_try;                                 // kern.surface_dp_try
void surface_dp_probe(void);
}

// The words of the log lines go to the data segment: the kernel's constant text has a fixed room (round 85, SurfaceAudio.cpp).
#pragma clang diagnostic ignored "-Wformat-security"
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] __attribute__((section("__DATA,__data"))) = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)

namespace {
constexpr uint64_t kSmem = 0xffe00000, kSmemBytes = 0x200000, kMutex = 0x01f43000, kIpcc = 0x03e04000, kDispcc = 0x0af00000;
constexpr uint64_t kController[SURFACE_TYPEC_PORTS] = {0x0af54000, 0x0af5c000};
constexpr uint16_t kHost = 19, kLinkWords = 478, kLinkOut = 479, kLinkIn = 480;       // shared memory: the control processor, its link's three items
constexpr uint32_t kBell = 46;                                                        // IPCC_MPROC_SOCCP
// The display clock controller: the bus clock of the whole display block, and for each of the two controllers its side-channel clock
// (branch, and the source selector behind it), then link, link interface and pixel clocks, which are only read here.
constexpr uint32_t kBusClock = 0x80b0, kAuxClock[SURFACE_TYPEC_PORTS] = {0x8064, 0x8080}, kAuxSource[SURFACE_TYPEC_PORTS] = {0x8234, 0x8298};
constexpr uint32_t kLinkClock[SURFACE_TYPEC_PORTS] = {0x804c, 0x8070}, kLinkBusClock[SURFACE_TYPEC_PORTS] = {0x8054, 0x8078}, kPixelClock[SURFACE_TYPEC_PORTS] = {0x805c, 0x8068};
constexpr uint32_t kIntentBytes = 256, kIntents = 8;
constexpr uint32_t kMainLink = 0x1000;                      // the controller's link block: its first word, bit 0: lanes are being driven
// Stage 3. The link clock's and the pixel clock's source selectors (command, then setting, then for the pixel clock the three words of
// its divider), which of their inputs is this port's PHY, and the link clock's fixed divider for the controller's bus side (read only).
constexpr uint32_t kLinkSource[SURFACE_TYPEC_PORTS] = {0x81e8, 0x827c}, kLinkSelect[SURFACE_TYPEC_PORTS] = {1, 2}, kLinkDivider[SURFACE_TYPEC_PORTS] = {0x8200, 0x8294};
constexpr uint32_t kPixelSource[SURFACE_TYPEC_PORTS] = {0x8204, 0x824c}, kPixelSelect[SURFACE_TYPEC_PORTS] = {2, 4};
// The link block's registers (Linux dp_reg.h), and the picture block: answered only while the link's clocks, and the pixel clock, run.
constexpr uint32_t kState = kMainLink + 0x04, kConfiguration = kMainLink + 0x08, kMvid = kMainLink + 0x10, kNvid = kMainLink + 0x18, kTotal = kMainLink + 0x1c;
constexpr uint32_t kStart = kMainLink + 0x20, kSync = kMainLink + 0x24, kActive = kMainLink + 0x28, kMisc = kMainLink + 0x2c, kBoundary = kMainLink + 0x30;
constexpr uint32_t kBoundary2 = kMainLink + 0x34, kLaneMap = kMainLink + 0x38, kReady = kMainLink + 0x40, kLevels = kMainLink + 0x44, kUnit = kMainLink + 0x4c;
constexpr uint32_t kPicture = 0x2000, kPictureRoom = 12;
// 1920 x 1080 at 60 Hz as every display takes it (CTA-861), for a display that names nothing smaller than its preferred picture.
constexpr surface_dp_picture kPlain = {148500, 1920, 1080, 280, 45, 88, 44, 4, 5, 1, 1, 0, 60000};
// The built-in panel's controller, the same kind as the ports' two, and its four clocks in the display clock block: read only.
constexpr uint64_t kPanel = 0x0af6c000;
constexpr uint32_t kPanelClocks[4] = {0x80a8, 0x80a0, 0x80a4, 0x809c};       // side channel, link, link's bus side, pixels

struct Window {
    IOMemoryMap *map = nullptr;
    volatile uint8_t *at = nullptr;
    bool open(uint64_t physical, uint64_t bytes)
    {
        if (at) return true;
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (!map) return false;
        at = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        return true;
    }
    // Every access with the fault caught: what does not answer is counted, not fatal.
    uint32_t read(uint64_t offset, uint32_t *faults = nullptr) const
    {
        uint32_t v = 0;
        uint64_t esr = 0;
        if (yoga_safe_mmio_rd32(reinterpret_cast<volatile uint32_t *>(at + offset), &v, &esr)) return v;
        if (faults) ++*faults;
        return 0xffffffffu;
    }
    void write(uint64_t offset, uint32_t v, uint32_t *faults = nullptr) const
    {
        uint64_t esr = 0;
        if (!yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(at + offset), v, &esr) && faults) ++*faults;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};

struct Port {
    surface_typec_report report;        // the last one
    bool reported, waiting, again;      // ever; one that the thread has not handled yet; the last one to be looked at once more
    bool asked;                         // the side channel is up for the display now there
    uint32_t reports, faults;
    surface_dp_aux_count count;
    // Stage 3. What the display said, and what is running for it now.
    bool known;                         // abilities and pictures below are this display's
    struct surface_dp_abilities abilities;
    uint8_t interval, alternate;        // how long it wants between two looks at a training pattern; its scrambler starts the other way
    surface_dp_picture picture[kPictureRoom];       // [0] the preferred one
    unsigned pictures;
    bool lanes, linkClocks, pixelClock, lit;        // the PHY's lanes are up; the controller's clocks run; a picture is being sent
    uint32_t watched;                   // how often the thread has looked at the display's state since the picture stayed
    uint32_t rate;                      // of the trained link
    unsigned width;                     // its lanes
    unsigned reversed;                  // the plug's way round when the display was asked
};
struct Dp {
    Window smem, mutex, bell, dispcc, controller[SURFACE_TYPEC_PORTS], panel;
    QcomSmem memory;
    QcomSmemPartition shared;
    QcomGlink link;
    QcomGlinkChannel *channel;
    bool up;
    bool looked;                        // the built-in panel's controller has been written down once
    uint32_t walked;                    // stage 3: the kinds of step that have run once; a kind's first run waits until its line is on the disk
    uint8_t store[kIntentBytes * kIntents];
    Port port[SURFACE_TYPEC_PORTS];
    uint32_t others, malformed, sent, unsent;
};
Dp *g;

void ring(void *) { g->bell.write(QCOM_IPCC_SEND, qcom_ipcc_id(kBell, QCOM_IPCC_SIGNAL_GLINK_QMP)); }

volatile uint8_t *item(uint16_t id, uint32_t *bytes = nullptr)
{
    uint32_t at = 0, size = 0;
    if (qcom_smem_find(&g->memory, &g->shared, id, &at, &size)) return nullptr;
    if (bytes) *bytes = size;
    return g->smem.at + at;
}
bool make(uint16_t id, uint32_t bytes)                      // as SurfaceAudio.cpp does: under the chip's own lock for this memory
{
    unsigned n = 0;
    for (; n < 1000; ++n) {
        g->mutex.write(0, 1);
        if (g->mutex.read(0) == 1) break;
        IODelay(10);
    }
    if (n == 1000) return false;
    const int r = qcom_smem_alloc(&g->memory, &g->shared, id, bytes);
    g->mutex.write(0, 0);
    return !r || r == QcomSmemExists;
}

void channelState(void *, QcomGlinkChannel *, int up) { g->up = up; }
void channelIn(void *, QcomGlinkChannel *, const uint8_t *bytes, uint32_t length)
{
    surface_typec_report r;
    const int kind = surface_typec_read(bytes, length, &r);
    if (kind < 0) ++g->malformed;
    else if (!kind) {
        // What else the processor says on this channel (build 7e8f5b8: four such messages in a start, no port report): the first twelve by
        // their three header words (owner, kind, code) and length, nothing of their contents.
        if (g->others < 12 && length >= 12) {
            uint32_t w[3];
            memcpy(w, bytes, sizeof(w));
            IOLog("Surface DP: another message: owner %u, kind %u, code %x, %u bytes\n", w[0], w[1], w[2], length);
        }
        ++g->others;
    }
    else {
        Port &p = g->port[r.port];
        p.report = r;
        p.reported = p.waiting = true;
        ++p.reports;
    }
}

bool turn()
{
    if (!g->link.rx.data) {
        uint32_t bytes = 0;
        if (volatile uint8_t *in = item(kLinkIn, &bytes)) qcom_glink_set_rx(&g->link, in, bytes);
    }
    return qcom_glink_poll(&g->link) != QcomGlinkCorrupt && !g->link.broken;
}
bool send(const uint8_t *bytes, uint32_t length)
{
    for (unsigned n = 0; n < 100; ++n) {                    // up to a second: the other side may have to hand out a buffer first
        const int r = qcom_glink_send(&g->link, g->channel, bytes, length);
        if (r == QcomGlinkOk) {
            ++g->sent;
            (void)turn();
            return true;
        }
        if (r != QcomGlinkAgain) break;
        IOSleep(10);
        if (!turn()) break;
    }
    ++g->unsent;
    return false;
}

// Words of a block as a line of text, and a controller's picture block and link block as four such lines.
void words(char *out, const Window &w, uint32_t from, unsigned count, uint32_t *faults)
{
    static const char digits[] = "0123456789abcdef";
    for (unsigned k = 0; k < count; ++k) {
        const uint32_t v = w.read(from + 4 * k, faults);
        for (int shift = 28; shift >= 0; shift -= 4) *out++ = digits[v >> shift & 15];
        *out++ = ' ';
    }
    *--out = 0;
}
void blocks(const char *whose, const Window &w, bool link, bool picture, uint32_t *faults)
{
    char text[16 * 9];
    for (uint32_t from = 0; picture && from < 0x80; from += 0x40) {
        words(text, w, kPicture + from, 16, faults);
        IOLog("Surface DP: %s, picture block at %x: %s\n", whose, from, text);
    }
    for (uint32_t from = 0; link && from < 0x80; from += 0x40) {
        words(text, w, kMainLink + from, 16, faults);
        IOLog("Surface DP: %s, link block at %x: %s\n", whose, from, text);
    }
}

// ---- stage 1: what is there, read only ------------------------------------------------------------------------------------------------
// Build cad920f, entry "tune" (perf:3 and dp:2), two starts: no desktop, the machine restarted by itself 21 to 22 s after the kernel's start, with no
// panic and no line of this file in the log. This thread's first step comes 20 s after the display driver's start, so the first thing it
// touches is the likely cause, and which one that is cannot be told: a line written just before the restart is not yet on the disk (the
// log is saved every 2 s). So each kind of access is announced first and then waited for 5 s: the last "next:" line in the log names it.
// 2026-12-31: every one of these accesses has run on the device in a dozen starts since, so the line is still written and nothing
// waits any more: the thread listens 22 s after the display driver's start, not 57 s, and a display plugged in early is not kept
// waiting for half a minute with its USB half already found.
#define SURFACE_DP_NEXT(words) do { IOLog("Surface DP: next: " words "\n"); } while (0)

void census()
{
    const Window &c = g->dispcc;
    uint32_t faults = 0;
    SURFACE_DP_NEXT("one read of the display clock block, its bus clock");
    const uint32_t bus = c.read(kBusClock, &faults);
    IOLog("Surface DP: the display clock block answers: bus clock=%x (%u not read)\n", bus, faults);
    SURFACE_DP_NEXT("the two ports' clock registers in the same block");
    IOLog("Surface DP: clocks: display bus=%x; port 0 aux=%x source=%x,%x link=%x,%x pixel=%x; port 1 aux=%x source=%x,%x link=%x,%x pixel=%x (%u not read)\n", bus,
          c.read(kAuxClock[0], &faults), c.read(kAuxSource[0], &faults), c.read(kAuxSource[0] + 4, &faults), c.read(kLinkClock[0], &faults), c.read(kLinkBusClock[0], &faults),
          c.read(kPixelClock[0], &faults), c.read(kAuxClock[1], &faults), c.read(kAuxSource[1], &faults), c.read(kAuxSource[1] + 4, &faults), c.read(kLinkClock[1], &faults),
          c.read(kLinkBusClock[1], &faults), c.read(kPixelClock[1], &faults), faults);
    for (unsigned n = 0; n < SURFACE_TYPEC_PORTS; ++n) {
        if (faults || bus >> 31) {
            IOLog("Surface DP: port %u: the display block's bus clock is off or not readable: the controller is not read\n", n);
            continue;
        }
        const Window &d = g->controller[n];
        uint32_t f = 0;
        // Build dba8f56 (2026-12-26): the machine restarted, with no panic, five seconds after "next: port 0's DisplayPort controller"; the
        // clock block had answered just before and had said that this port's clocks are off (aux, link and pixel 88000000, bit 31) with the
        // display bus clock on. So a controller is read only while its side channel's clock runs, and its link block only while the link's
        // two clocks run: with them off the read is not answered, and what follows is a restart, not a fault this code could catch.
        const bool aux = !(c.read(kAuxClock[n], &f) >> 31), link = !(c.read(kLinkClock[n], &f) >> 31) && !(c.read(kLinkBusClock[n], &f) >> 31);
        if (f || !aux) {
            IOLog("Surface DP: port %u: its controller's clock is off (as the firmware leaves a port with no display): the controller is not read\n", n);
        } else {
            if (n == 0) SURFACE_DP_NEXT("port 0's DisplayPort controller, its clock is on");
            else SURFACE_DP_NEXT("port 1's DisplayPort controller, its clock is on");
            const uint32_t version = d.read(0, &f);
            IOLog("Surface DP: port %u: controller version=%x reset=%x phy=%x status=%x,%x channel=%x (%u not read)\n", n, version, d.read(0x10, &f), d.read(0x14, &f),
                  d.read(0x20, &f), d.read(0x24, &f), d.read(0x230, &f), f);
            if (link) IOLog("Surface DP: port %u: main link=%x state=%x (%u not read)\n", n, d.read(kMainLink, &f), d.read(kMainLink + 4, &f), f);
            // A port the firmware left with a display running (one that was plugged in before the start): all of it, as a pattern
            // to hold ours against. Read only; such a port is not touched afterwards either (ask() leaves a controller that drives lanes).
            if (link) {
                char text[16 * 9];
                const bool pixels = !(c.read(kPixelClock[n], &f) >> 31);
                blocks(n ? "port 1 as the firmware left it" : "port 0 as the firmware left it", d, true, pixels, &f);
                words(text, c, kLinkSource[n], 6, &f);
                IOLog("Surface DP: port %u as the firmware left it: link clock source and after: %s\n", n, text);
                words(text, c, kPixelSource[n], 6, &f);
                IOLog("Surface DP: port %u as the firmware left it: pixel clock source and after: %s (%u not read)\n", n, text, f);
            }
        }
        if (n == 0) SURFACE_DP_NEXT("port 0's PHY, its DisplayPort registers, read only");
        else SURFACE_DP_NEXT("port 1's PHY, its DisplayPort registers, read only");
        surface_usb3_dp_describe(n, "as found");
    }
}

// ---- stage 2: the side channel and what the display says -----------------------------------------------------------------------------
uint32_t ioRead(void *ctx, uint32_t at)
{
    const unsigned n = static_cast<unsigned>(reinterpret_cast<uintptr_t>(ctx));
    return g->controller[n].read(at, &g->port[n].faults);
}
void ioWrite(void *ctx, uint32_t at, uint32_t value)
{
    const unsigned n = static_cast<unsigned>(reinterpret_cast<uintptr_t>(ctx));
    g->controller[n].write(at, value, &g->port[n].faults);
}
void ioWait(void *, uint32_t microseconds)
{
    if (microseconds >= 1000) IOSleep((microseconds + 999) / 1000);
    else IODelay(microseconds);
}

void hex(char *out, const uint8_t *bytes, unsigned count)
{
    static const char digits[] = "0123456789abcdef";
    for (unsigned n = 0; n < count; ++n) {
        *out++ = digits[bytes[n] >> 4];
        *out++ = digits[bytes[n] & 15];
    }
    *out = 0;
}

// 1 when the display's abilities and identity were read.
bool ask(unsigned n, const struct surface_typec_plan &plan)
{
    Port &p = g->port[n];
    const Window &c = g->dispcc;
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    p.faults = 0;
    p.count = {};
    p.known = false;
    p.reversed = plan.reversed;
    IOLog("Surface DP: port %u: asking the display (%u lanes, plug %s)\n", n, plan.lanes, plan.reversed ? "reversed" : "normal");
    if (surface_dp_stage < 3) IOSleep(2200);                // stage 2 alone, as it ran: the line above is on the disk before the first write

    uint32_t faults = 0;
    const uint32_t bus = c.read(kBusClock, &faults);
    if (faults || bus >> 31) {
        IOLog("Surface DP: port %u: the display block's bus clock is off (%x): nothing done\n", n, bus);
        return false;
    }
    // A controller that drives lanes is somebody's picture (the built-in panel has its own controller, so this is not expected): the
    // steps below reset the controller, so it is left alone.
    // Its link block answers only while the link's clocks run (census above tells what a read without them did), and without them no
    // lanes are driven: so the clocks are asked first.
    const bool linkOn = !(c.read(kLinkClock[n], &faults) >> 31) && !(c.read(kLinkBusClock[n], &faults) >> 31) && !(c.read(kAuxClock[n], &faults) >> 31);
    const uint32_t running = linkOn && !faults ? g->controller[n].read(kMainLink, &faults) : 0;
    if (faults || (running & 1)) {
        IOLog("Surface DP: port %u: the controller is driving lanes or is not readable (main link %x): nothing done\n", n, running);
        return false;
    }
    // The side channel's clock: from the crystal, undivided, as Linux sets it.
    const uint32_t sourceWas = c.read(kAuxSource[n] + 4, &faults), clockWas = c.read(kAuxClock[n], &faults);
    if (sourceWas & 0x71f) {
        c.write(kAuxSource[n] + 4, 0, &faults);
        c.write(kAuxSource[n], 1, &faults);                 // take the new setting over
        for (unsigned k = 0; k < 100 && (c.read(kAuxSource[n], &faults) & 1); ++k) IODelay(10);
    }
    c.write(kAuxClock[n], clockWas | 1, &faults);
    unsigned k = 0;
    for (; k < 200 && (c.read(kAuxClock[n], &faults) >> 31); ++k) IODelay(10);
    if (faults || k == 200) {
        IOLog("Surface DP: port %u: the side channel's clock does not start (was %x, source %x; is %x; %u not read)\n", n, clockWas, sourceWas, c.read(kAuxClock[n]), faults);
        return false;
    }

    surface_dp_aux_phy_reset(&io);
    // Stage 3, a display on all four lanes: the PHY becomes DisplayPort's alone and is set up from reset for that, as Linux does when
    // what the lanes carry changes. USB 3 on this port is refused until the display is gone (USB 2 goes on: the display's own hub).
    if (surface_dp_stage >= 3 && plan.lanes == 4) {
        surface_usb3_dp_take(n);
        IOLog("Surface DP: port %u: all four lanes are the display's: the PHY is taken from USB 3\n", n);
    }
    unsigned cold = 0;
    const int phy = surface_usb3_dp_aux(n, plan.reversed, plan.lanes, &cold);
    surface_usb3_dp_describe(n, phy ? "not set up" : cold ? "set up from reset" : "set up beside what ran");
    if (phy || p.faults) {
        IOLog("Surface DP: port %u: the PHY's side-channel part was not set up (step %d, %u controller accesses failed)\n", n, phy, p.faults);
        surface_usb3_dp_off(n);                             // and USB 3 may have the lanes again
        return false;
    }
    surface_dp_aux_start(&io);
    IOSleep(2);
    p.asked = true;

    uint8_t dpcd[16] = {}, more[16] = {}, state[8] = {};
    char text[2 * 16 + 1];
    uint32_t how = surface_dp_aux(&io, &p.count, 1, 1, 0x000, dpcd, 16, 16);
    if (how) {
        IOLog("Surface DP: port %u: the display does not answer on the side channel: %x (requests %u, timeouts %u, later %u, faults %u, silent %u, channel resets %u; "
              "controller status %x, channel %x, accesses failed %u)\n", n, how, p.count.requests, p.count.timeouts, p.count.deferred, p.count.faults, p.count.silent,
              p.count.resets, ioRead(io.ctx, 0x20), ioRead(io.ctx, 0x230), p.faults);
        surface_usb3_dp_describe(n, "no answer");
        return false;
    }
    struct surface_dp_abilities a;
    surface_dp_abilities(dpcd, &a);
    p.abilities = a;
    p.interval = dpcd[14];
    p.alternate = dpcd[13] & 1;
    hex(text, dpcd, 16);
    IOLog("Surface DP: port %u: the display answers: %s: DisplayPort %x.%x, up to %u lanes at rate code %x, enhanced framing %u, patterns 3/4 %u/%u, spread %u%s\n", n, text,
          a.revision >> 4, a.revision & 15, a.lanes, a.rate, a.enhanced_framing, a.pattern3, a.pattern4, a.spread, a.valid ? "" : " (not values the standard knows)");
    if (a.more && !surface_dp_aux(&io, &p.count, 1, 1, 0x2200, more, 16, 8)) {
        struct surface_dp_abilities b;
        surface_dp_abilities(more, &b);
        hex(text, more, 16);
        IOLog("Surface DP: port %u: its longer list: %s: up to %u lanes at rate code %x%s\n", n, text, b.lanes, b.rate, b.valid ? "" : " (not valid)");
    }
    if (!surface_dp_aux(&io, &p.count, 1, 1, 0x200, state, 8, 8)) {
        hex(text, state, 8);
        IOLog("Surface DP: port %u: its state (sink count, service request, lane status): %s\n", n, text);
    }

    // The identity. Its bytes are not logged: the serial number is among them.
    static uint8_t block[128];
    // An adapter to HDMI can still be fetching the display's own block and answers with a refusal or with bytes that do not add up until it
    // has it (the OPPO Pad Mini port's finding, 23a885e): asked again for up to half a second.
    struct surface_dp_identity e = {};
    unsigned round = 0;
    do {
        if (round) IOSleep(50);
        how = surface_dp_aux_identity(&io, &p.count, 0, block);
        if (!how) surface_dp_identity(block, &e);
    } while ((how || !e.valid) && ++round < 10);
    if (round) IOLog("Surface DP: port %u: identity asked for %u times\n", n, round < 10 ? round + 1 : round);
    if (how || !e.valid) {
        IOLog("Surface DP: port %u: identity not read: %x, %s (requests %u, done %u, later %u, timeouts %u, short %u)\n", n, how, how ? "a request failed" : "its sum or header is wrong",
              p.count.requests, p.count.done, p.count.deferred, p.count.timeouts, p.count.short_answers);
        return false;
    }
    IOLog("Surface DP: port %u: display %s %04x \"%s\", EDID %u.%u, %u x %u cm, %u more block(s)\n", n, e.maker, e.product, e.name, e.version, e.revision, e.width_cm,
          e.height_cm, e.more_blocks);
    if (e.has_picture) {
        const surface_dp_picture &m = e.picture;
        IOLog("Surface DP: port %u: preferred picture %u x %u at %u.%03u Hz%s: pixel clock %u kHz, blank %u/%u, front %u/%u, sync %u/%u (%c/%c)\n", n, m.width, m.height,
              m.refresh_mhz / 1000, m.refresh_mhz % 1000, m.interlaced ? " interlaced" : "", m.pixel_khz, m.h_blank, m.v_blank, m.h_front, m.v_front, m.h_sync, m.v_sync,
              m.h_positive ? '+' : '-', m.v_positive ? '+' : '-');
    }
    // Stage 3: every picture the display names, the preferred one first; from its second block too.
    p.pictures = 0;
    if (surface_dp_stage >= 3 && e.has_picture) {
        p.picture[p.pictures++] = e.picture;
        surface_dp_picture named[kPictureRoom];
        unsigned count = surface_dp_pictures(block, 0, named, kPictureRoom);
        for (unsigned i = 0; i < count && p.pictures < kPictureRoom; ++i) if (named[i].pixel_khz != e.picture.pixel_khz || named[i].width != e.picture.width) p.picture[p.pictures++] = named[i];
        if (e.more_blocks && !surface_dp_aux_identity(&io, &p.count, 1, block)) {
            count = surface_dp_pictures(block, 1, named, kPictureRoom);
            for (unsigned i = 0; i < count && p.pictures < kPictureRoom; ++i) p.picture[p.pictures++] = named[i];
        }
        for (unsigned i = 1; i < p.pictures; ++i) {
            const surface_dp_picture &m = p.picture[i];
            IOLog("Surface DP: port %u: it also names %u x %u at %u.%03u Hz%s, pixel clock %u kHz\n", n, m.width, m.height, m.refresh_mhz / 1000, m.refresh_mhz % 1000,
                  m.interlaced ? " interlaced" : "", m.pixel_khz);
        }
    }
    p.known = a.valid && e.has_picture;
    IOLog("Surface DP: port %u: side channel totals: requests %u, done %u, later %u, timeouts %u, faults %u, short %u, channel resets %u, accesses failed %u\n", n,
          p.count.requests, p.count.done, p.count.deferred, p.count.timeouts, p.count.faults, p.count.short_answers, p.count.resets, p.faults);
    return p.known;
}

// ---- stage 3: the lanes, the link, the controller's own test picture (2026-12-31) ---------------------------------------------------
// The order is Linux's (drivers/gpu/drm/msm/dp/dp_ctrl.c: msm_dp_ctrl_on_link, msm_dp_ctrl_link_train, msm_dp_ctrl_on_stream; dp_panel.c:
// msm_dp_panel_timing_cfg and the test picture of msm_dp_panel_tpg_enable) and that of the OPPO Pad Mini port's Opd2515Dp.cpp
// (s2TrainLinkLocked, s2ConfigureStreamLocked; commit a5221464, BSD-2-Clause-Patent), which lights the same controller's test picture
// with the picture block's wide data path off. Register names: Linux dp_reg.h. The PHY's part is SurfaceUsb3.cpp's.
//
// Three settings, tried in this order until the display says it is in step with a picture (bit 0 of its status at 0x205):
//   1  the display's preferred picture, one pixel a clock tick (what the OPPO port runs; for 3840 x 2160 at 60 Hz the pixel clock is
//      then above 500 MHz, which nothing has shown this controller to take or not to take);
//   2  the same picture, two pixels a tick at half the clock (what Linux runs with the display processor's picture; whether the
//      controller's own test picture follows that setting is not known);
//   3  a small picture: the largest the display names up to 300 MHz that Linux's own numbers are at hand for, else 1920 x 1080 at 60 Hz.
// Each stays for four seconds. If the display reports none of them, the first is set up again and left: a display need not keep
// that status bit. kern.surface_dp_try=N sets one of them up and leaves it.
// A kind of step run for the first time since the start may be what restarts the machine (stage 1's census tells how that looked):
// its line is given the time to reach the disk first. All five kinds ran on the device (builds c1fcf88 and 67522b4, five pictures),
// so they are counted as run from the start now and nothing waits: a display that is plugged in has its picture within a second.
#define SURFACE_DP_STEP(n, kind, words) do { IOLog("Surface DP: port %u: next: " words "\n", n); if (!(g->walked >> (kind) & 1)) { g->walked |= 1u << (kind); IOSleep(2200); } } while (0)
enum { kTrained, kNoClock, kNotEqual, kNoPattern, kNoChannel };

// A clock source's new setting taken over: 1 when the clock block says so within 10 ms. It does not while the input it is set to
// stands still, which is how a PLL that does not run shows here.
bool takeOver(uint32_t at, uint32_t *faults)
{
    const Window &c = g->dispcc;
    c.write(at, c.read(at, faults) | 1, faults);
    for (unsigned k = 0; k < 1000; ++k) {
        if (!(c.read(at, faults) & 1)) return true;
        IODelay(10);
    }
    return false;
}
bool gate(uint32_t at, bool on, uint32_t *faults)
{
    const Window &c = g->dispcc;
    const uint32_t was = c.read(at, faults);
    c.write(at, on ? was | 1 : was & ~1u, faults);
    if (!on) return true;
    for (unsigned k = 0; k < 500; ++k) {
        if (!(c.read(at, faults) >> 31)) return true;
        IODelay(10);
    }
    return false;
}
bool put(const surface_dp_aux_io &io, Port &p, uint32_t address, const uint8_t *bytes, uint32_t length)
{
    uint8_t copy[16];
    memcpy(copy, bytes, length);
    return !surface_dp_aux(&io, &p.count, 1, 0, address, copy, length, 8);
}
bool get(const surface_dp_aux_io &io, Port &p, uint32_t address, uint8_t *bytes, uint32_t length)
{
    return !surface_dp_aux(&io, &p.count, 1, 1, address, bytes, length, 8);
}

// Drive level and emphasis: on the PHY, and the display told.
bool levels(unsigned n, const surface_dp_aux_io &io, uint32_t rate, unsigned lanes, uint8_t swing, uint8_t emphasis)
{
    const int phy = surface_usb3_dp_levels(n, rate, swing, emphasis);
    uint8_t bytes[4];
    memset(bytes, surface_dp_level_byte(swing, emphasis), sizeof(bytes));
    const bool told = put(io, g->port[n], 0x103, bytes, lanes);
    if (phy || !told) IOLog("Surface DP: port %u: drive level %u with emphasis %u: %s\n", n, swing, emphasis, phy ? "the PHY has no setting for the pair" : "the display could not be told");
    return !phy && told;
}

// The controller sends training pattern 1 to 4: 1 when it says so.
bool pattern(unsigned n, unsigned which)
{
    Port &p = g->port[n];
    const Window &d = g->controller[n];
    d.write(kState, 1u << (which - 1), &p.faults);
    for (unsigned k = 0; k < 20; ++k) {
        if (d.read(kReady, &p.faults) & (1u << (which + 2))) return true;
        IOSleep(1);
    }
    return false;
}

// One training of the link as the standard has it: the display finds the clock on every lane (pattern 1), then the symbols (pattern
// 4, 3 or 2, the best it knows), each with the drive level and emphasis it asks for.
int train(unsigned n, const surface_dp_aux_io &io, uint32_t rate, unsigned lanes, uint8_t status[6], uint8_t *swing, uint8_t *emphasis, unsigned *second)
{
    Port &p = g->port[n];
    const Window &d = g->controller[n];
    const uint32_t interval = p.interval & 0x7f;
    const uint32_t clockWait = p.abilities.revision >= 0x14 || !interval ? 100 : interval * 4000, equalWait = interval ? interval * 4000 : 400;
    uint8_t v = 0, e = 0, set = 0x21;                       // pattern 1, not scrambled
    *swing = *emphasis = 0;
    *second = 0;
    d.write(kState, 0, &p.faults);
    if (!pattern(n, 1)) return kNoPattern;
    if (!put(io, p, 0x102, &set, 1) || !levels(n, io, rate, lanes, 0, 0)) return kNoChannel;
    for (unsigned same = 0, all = 0;;) {
        ioWait(nullptr, clockWait);
        if (!get(io, p, 0x202, status, 6)) return kNoChannel;
        if (surface_dp_clock_locked(status, lanes)) break;
        if (v >= 3 || ++all >= 10) return kNoClock;
        const uint8_t was = v;
        surface_dp_asked_levels(status, lanes, &v, &e);
        same = v == was ? same + 1 : 0;
        if (same >= 4) return kNoClock;
        *swing = v;
        *emphasis = e;
        if (!levels(n, io, rate, lanes, v, e)) return kNoChannel;
    }
    *second = p.abilities.pattern4 ? 4 : p.abilities.pattern3 ? 3 : 2;
    set = *second == 4 ? 0x07 : *second == 3 ? 0x23 : 0x22;
    d.write(kState, 0, &p.faults);
    if (!pattern(n, *second)) return kNoPattern;
    if (!put(io, p, 0x102, &set, 1)) return kNoChannel;
    for (unsigned k = 0; k < 6; ++k) {
        ioWait(nullptr, equalWait);
        if (!get(io, p, 0x202, status, 6)) return kNoChannel;
        if (surface_dp_equalized(status, lanes)) return kTrained;
        surface_dp_asked_levels(status, lanes, &v, &e);
        *swing = v;
        *emphasis = e;
        if (!levels(n, io, rate, lanes, v, e)) return kNoChannel;
    }
    return kNotEqual;
}

// Between two trainings (Linux msm_dp_ctrl_reinitialize_mainlink): the controller stops sending, its link clocks and the PLL go off.
void rest(unsigned n)
{
    Port &p = g->port[n];
    const Window &d = g->controller[n];
    uint32_t faults = 0;
    if (p.linkClocks) {
        d.write(kMainLink, d.read(kMainLink, &p.faults) & ~1u, &p.faults);
        gate(kLinkBusClock[n], false, &faults);
        gate(kLinkClock[n], false, &faults);
        p.linkClocks = false;
    }
    if (p.lanes) surface_usb3_dp_lanes_off(n);
    p.lanes = false;
    IOSleep(20);
}

// All of stage 3 off again, in Linux's order (msm_dp_ctrl_off_link): the picture, what the controller sends, the controller's reset, its
// clocks, the PLL. stay: the display is still there and is asked again. Powering the PLL down takes the PHY's side-channel circuit
// down with it (Linux: "aux channel down, reinit phy" in msm_dp_ctrl_deinitialize_mainlink), so both halves of the side channel are
// set up again: the controller's after its reset, the PHY's after the PLL is off.
void down(unsigned n, bool stay)
{
    Port &p = g->port[n];
    const Window &d = g->controller[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    uint32_t faults = 0;
    if (!p.lanes && !p.linkClocks && !p.pixelClock) return;
    if (p.pixelClock && p.linkClocks) {
        d.write(kPicture + 0x60, 0, &p.faults);             // the test picture, its switch, the picture block's timing
        d.write(kPicture + 0x00, 0, &p.faults);
        d.write(kPicture + 0x10, 0, &p.faults);
    }
    if (p.linkClocks) {
        d.write(kState, 0x100, &p.faults);                  // idle symbols: the display sees the picture end
        IOSleep(30);
        d.write(kState, 0, &p.faults);
        d.write(kMainLink, d.read(kMainLink, &p.faults) & ~1u, &p.faults);
        if (stay) surface_dp_aux_start(&io);                // the controller's reset, and the side channel again
        else {
            d.write(0x10, 1, &p.faults);
            IOSleep(1);
            d.write(0x10, 0, &p.faults);
        }
    }
    if (p.pixelClock) gate(kPixelClock[n], false, &faults);
    if (p.linkClocks) {
        gate(kLinkBusClock[n], false, &faults);
        gate(kLinkClock[n], false, &faults);
    }
    int again = 0;
    if (p.lanes) {
        surface_usb3_dp_lanes_off(n);
        unsigned cold = 0;
        if (stay) again = surface_usb3_dp_aux(n, p.reversed, 4, &cold);
    }
    IOLog("Surface DP: port %u: picture, link and lanes off (%u clock and %u controller accesses failed so far; the PHY's side channel again: %d)\n", n, faults, p.faults, again);
    p.lanes = p.linkClocks = p.pixelClock = p.lit = false;
}

// One setting set up from the PLL to the picture. 1 when the controller says it sends the picture; what the display says of it is
// the caller's to ask. On 0 whatever was switched on is still on: down() follows.
bool light(unsigned n, const struct surface_typec_plan &plan, const surface_dp_picture &m, bool wide)
{
    Port &p = g->port[n];
    const Window &c = g->dispcc, &d = g->controller[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    const struct surface_dp_abilities &a = p.abilities;
    const uint32_t highest = surface_dp_rate_of(a.rate);
    uint32_t rate = highest, faults = 0;
    unsigned lanes = a.lanes < plan.lanes ? a.lanes : plan.lanes, second = 0;
    uint8_t status[6] = {}, swing = 0, emphasis = 0;
    const uint8_t none = 0, wake = 1;
    char text[2 * 6 + 1];
    int how = kNoChannel;
    static const char *const came[] = {"trained", "the display did not find the clock", "the display found the clock and not the symbols", "the controller did not send the pattern",
                                       "the side channel or the PHY's drive setting failed"};

    IOLog("Surface DP: port %u: a picture of %u x %u at %u.%03u Hz, pixel clock %u kHz%s; the link: up to %u lanes at %u.%02u Gbit/s\n", n, m.width, m.height, m.refresh_mhz / 1000,
          m.refresh_mhz % 1000, m.pixel_khz, wide ? ", two pixels a clock tick" : "", lanes, highest / 100, highest % 100);
    if (!highest || !surface_dp_fits(m.pixel_khz, rate, lanes)) {
        IOLog("Surface DP: port %u: the link cannot carry this picture: not tried\n", n);
        return false;
    }
    if (!put(io, p, 0x600, &wake, 1)) IOLog("Surface DP: port %u: the display could not be told to wake\n", n);
    IOSleep(2);

    for (unsigned round = 1; round <= 4; ++round) {
        if (round > 1) rest(n);
        SURFACE_DP_STEP(n, 0, "the PHY's PLL and lane drivers");
        // A status that did not come does not end the try (SurfaceUsb3.h tells why): the next step shows whether the PLL's clock runs.
        uint32_t seen[5] = {};
        const int phy = surface_usb3_dp_lanes(n, plan.reversed, lanes, rate, seen);
        p.lanes = true;
        IOLog("Surface DP: port %u: try %u, %u lanes at %u.%02u Gbit/s: PLL and lanes: %s (step %d); PLL ready %x, PLL status %x, PHY status %x; at the other place: ready %x, status %x\n",
              n, round, lanes, rate / 100, rate % 100, !phy ? "every status came" : phy < 100 ? "NOT set up" : "a status did NOT come", phy, seen[0], seen[1], seen[2], seen[3], seen[4]);
        if (phy) surface_usb3_dp_describe(n, "a status did not come");
        if (phy && phy < 100) return false;

        SURFACE_DP_STEP(n, 1, "the link's clock, from the PHY's PLL");
        c.write(kLinkSource[n] + 4, (c.read(kLinkSource[n] + 4, &faults) & ~0x371fu) | kLinkSelect[n] << 8 | 1, &faults);
        const bool taken = takeOver(kLinkSource[n], &faults);
        const bool runs = taken && gate(kLinkClock[n], true, &faults) && gate(kLinkBusClock[n], true, &faults);
        IOLog("Surface DP: port %u: link clock: source %x,%x %s; clocks %x and %x %s; divider %x (%u not read)\n", n, c.read(kLinkSource[n], &faults),
              c.read(kLinkSource[n] + 4, &faults), taken ? "taken over" : "NOT taken over (the PLL's clock does not arrive)", c.read(kLinkClock[n], &faults),
              c.read(kLinkBusClock[n], &faults), runs ? "run" : "do NOT run", c.read(kLinkDivider[n], &faults), faults);
        if (!runs || faults) {
            gate(kLinkBusClock[n], false, &faults);
            gate(kLinkClock[n], false, &faults);
            return false;
        }
        p.linkClocks = true;

        SURFACE_DP_STEP(n, 2, "the controller's link block, then training");
        const uint32_t link = d.read(kMainLink, &p.faults) & ~3u;
        d.write(kMainLink, link, &p.faults);
        d.write(kMainLink, link | 2, &p.faults);            // its reset
        d.write(kMainLink, link, &p.faults);
        d.write(kMainLink, link | 1 | 1u << 25, &p.faults);
        d.write(kConfiguration, surface_dp_link_word(lanes, a.enhanced_framing, p.alternate), &p.faults);
        d.write(kLaneMap, 0xe4, &p.faults);                 // lane 0 to 3 in order: the PHY turns them for a reversed plug
        if (p.faults) {
            IOLog("Surface DP: port %u: the controller's link block does not answer (%u accesses failed)\n", n, p.faults);
            return false;
        }
        const uint8_t set[2] = {surface_dp_code_of(rate), static_cast<uint8_t>(lanes | (a.enhanced_framing ? 0x80 : 0))}, spread[2] = {static_cast<uint8_t>(a.spread ? 0x10 : 0), 1};
        bool told = put(io, p, 0x100, set, 2) && put(io, p, 0x107, spread, 2);
        if (p.alternate) told = put(io, p, 0x10a, &wake, 1) && told;
        how = told ? train(n, io, rate, lanes, status, &swing, &emphasis, &second) : kNoChannel;
        d.write(kState, 0, &p.faults);
        hex(text, status, 6);
        IOLog("Surface DP: port %u: try %u, %u lanes at %u.%02u Gbit/s: %s; drive level %u, emphasis %u, second pattern %u; the display's status %s; controller %x, levels %x\n", n,
              round, lanes, rate / 100, rate % 100, told ? came[how] : "the display could not be told the link's setting", swing, emphasis, second, text, d.read(kReady, &p.faults),
              d.read(kLevels, &p.faults));
        if (how == kTrained) break;
        (void)put(io, p, 0x102, &none, 1);
        if (how == kNoPattern || how == kNoChannel) return false;      // a slower link does not mend these
        if (round == 4 || !surface_dp_fall_back(how == kNotEqual, status, &rate, highest, &lanes)) {
            IOLog("Surface DP: port %u: no slower link is left to try\n", n);
            return false;
        }
        if (!surface_dp_fits(m.pixel_khz, rate, lanes)) {
            IOLog("Surface DP: port %u: what is left (%u lanes at %u.%02u Gbit/s) cannot carry this picture\n", n, lanes, rate / 100, rate % 100);
            return false;
        }
    }
    if (how != kTrained) return false;
    (void)put(io, p, 0x102, &none, 1);                      // training is over
    ioWait(nullptr, (p.interval & 0x7f) ? (p.interval & 0x7f) * 4000u : 400u);
    p.rate = rate;
    p.width = lanes;

    SURFACE_DP_STEP(n, 3, "the pixel clock, divided from the PHY's PLL");
    const uint32_t source = surface_usb3_dp_pixel_source(rate), tick = wide ? m.pixel_khz / 2 : m.pixel_khz;
    struct surface_dp_clock k;
    surface_dp_pixel_clock(tick, source, &k);
    if (k.divided) {
        c.write(kPixelSource[n] + 8, k.m_reg, &faults);
        c.write(kPixelSource[n] + 0xc, k.n_reg, &faults);
        c.write(kPixelSource[n] + 0x10, k.d_reg, &faults);
    }
    c.write(kPixelSource[n] + 4, (c.read(kPixelSource[n] + 4, &faults) & ~0x371fu) | kPixelSelect[n] << 8 | (k.divided ? 0x2000u : 0), &faults);
    const bool taken = takeOver(kPixelSource[n], &faults);
    const bool runs = taken && gate(kPixelClock[n], true, &faults);
    IOLog("Surface DP: port %u: pixel clock %u kHz = %u kHz * %u / %u: source %x,%x %s; clock %x %s (%u not read)\n", n, tick, source, k.m, k.n, c.read(kPixelSource[n], &faults),
          c.read(kPixelSource[n] + 4, &faults), taken ? "taken over" : "NOT taken over", c.read(kPixelClock[n], &faults), runs ? "runs" : "does NOT run", faults);
    if (!runs || faults) {
        gate(kPixelClock[n], false, &faults);
        return false;
    }
    p.pixelClock = true;

    SURFACE_DP_STEP(n, 4, "the controller's picture block: timing and the test picture");
    struct surface_dp_timing t;
    surface_dp_timing(&m, &t);
    uint32_t mvid = 0, nvid = 0, unit[3] = {};
    surface_dp_stream_clock(&k, rate, source, wide, &mvid, &nvid);
    bool listed = false;
    for (const SurfaceDpTuRow &r : kDpTu) {
        if (r.pixel_khz != m.pixel_khz || r.width != m.width || r.total != m.width + m.h_blank || r.rate != rate || r.lanes != lanes) continue;
        unit[0] = r.tu;
        unit[1] = r.boundary;
        unit[2] = r.second;
        listed = true;
    }
    if (!listed) surface_dp_transfer_unit(m.pixel_khz, m.width, rate, lanes, &unit[0], &unit[1]);
    const uint32_t version = d.read(0, &p.faults);
    d.write(kMainLink, d.read(kMainLink, &p.faults) | (version >= 0x10020000 ? 3u << 23 : 1u << 23), &p.faults);
    d.write(kMisc, (d.read(kMisc, &p.faults) & ~0xe0u) | 0x21, &p.faults);       // 8 bits a colour, the pixel clock in step with the link's
    d.write(kTotal, t.total, &p.faults);
    d.write(kStart, t.start, &p.faults);
    d.write(kSync, t.sync, &p.faults);
    d.write(kActive, t.active, &p.faults);
    const uint32_t path = d.read(kPicture + 0x14, &p.faults);
    d.write(kPicture + 0x14, wide ? path | 0x10 : path & ~0x10u, &p.faults);
    d.write(kMvid, mvid, &p.faults);
    d.write(kNvid, nvid, &p.faults);
    d.write(kPicture + 0x7c, 0, &p.faults);                 // no compression
    d.write(kPicture + 0x88, 0, &p.faults);                 // one stream
    d.write(kBoundary, unit[1], &p.faults);
    d.write(kUnit, unit[0], &p.faults);
    d.write(kBoundary2, unit[2], &p.faults);
    // The picture block's own timing and its chequered pattern, 8 bits a colour, red green blue.
    d.write(kPicture + 0x18, t.hsync_ctl, &p.faults);
    d.write(kPicture + 0x1c, t.vsync_period, &p.faults);
    d.write(kPicture + 0x24, t.vsync_pulse, &p.faults);
    d.write(kPicture + 0x20, 0, &p.faults);
    d.write(kPicture + 0x28, 0, &p.faults);
    d.write(kPicture + 0x4c, t.display_hctl, &p.faults);
    d.write(kPicture + 0x50, 0, &p.faults);
    d.write(kPicture + 0x2c, t.v_start, &p.faults);
    d.write(kPicture + 0x34, t.v_end, &p.faults);
    for (uint32_t at = 0x30; at <= 0x48; at += 4) if (at != 0x34) d.write(kPicture + at, 0, &p.faults);
    d.write(kPicture + 0x58, 0, &p.faults);
    d.write(kPicture + 0x60, 0x100, &p.faults);
    d.write(kPicture + 0x64, 0x5, &p.faults);
    d.write(kPicture + 0x00, 1, &p.faults);
    d.write(kPicture + 0x10, 1, &p.faults);
    d.write(kState, 0x80, &p.faults);                       // send the picture
    bool sends = false;
    for (unsigned w = 0; w < 100 && !sends; ++w) {
        sends = d.read(kReady, &p.faults) & 1;
        if (!sends) IOSleep(2);
    }
    IOLog("Surface DP: port %u: stream: clock words %x / %x, unit %x, boundaries %x %x (%s), version %x, picture block %x %x; the controller %s (ready %x, status %x %x; %u accesses failed)\n",
          n, mvid, nvid, unit[0], unit[1], unit[2], listed ? "Linux's numbers" : "estimated", version, d.read(kPicture + 0x60, &p.faults), d.read(kPicture + 0x14, &p.faults),
          sends ? "sends the picture" : "does NOT say it sends the picture", d.read(kReady, &p.faults), d.read(0x20, &p.faults), d.read(0x24, &p.faults), p.faults);
    return sends && !p.faults;
}

// What the display says of what it receives, asked for up to `milliseconds`: 1 when it is in step with a picture.
bool received(unsigned n, unsigned milliseconds)
{
    Port &p = g->port[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    uint8_t status[6] = {};
    char text[2 * 6 + 1] = "";
    bool in = false, read = false;
    for (unsigned waited = 0; waited < milliseconds && !in; waited += 250) {
        IOSleep(250);
        read = get(io, p, 0x202, status, 6);
        in = read && (status[3] & 1);
    }
    if (read) hex(text, status, 6);
    IOLog("Surface DP: port %u: the display's status %s: lanes %s, a picture %s\n", n, read ? text : "not read", read && surface_dp_equalized(status, p.width) ? "in step" : "NOT in step",
          in ? "is received" : "is NOT reported");
    return in;
}

// ---- what is in the picture (2026-12-31, after build c1fcf88 on the device) -----------------------------------------------------------
// The display says it receives a picture and shows none. Three looks, all while the picture is sent:
//   the controller's picture block and link block as they are, and beside them the same words of the built-in panel's controller,
//   which is the same kind (version 20010000), was set up by the firmware and shows a picture (read only);
//   the display's own sums over the red, green and blue of a frame (its registers 0x240 to 0x246, the standard's test of a picture):
//   a frame that is all black and one that is not have different sums, and a sum that does not change with the pattern says that
//   the pattern is not what goes out;
//   the pattern generator's nine kinds one after the other, two and a half seconds each, for the display's sums and for the eye.
// Then three guesses, each taken back: the generator's limits for a colour if they are found at nothing, the main link without the
// update mode Linux sets (the firmware's panel controller runs without it), and bit 19 of the link's setup, which the firmware has
// set on the panel's controller and Linux does not name. Last, the generator's switch and its timing engine off and on again: does
// the display stay in step without them? The generator's registers beside its two that Linux writes are placed by
// the layout of the display processor's own generator (dpu_hw_intf.c: main control, video, limits, rectangle, first value, frames,
// mapping, in that order), which the two Linux writes fit.
// The display's sums of a frame, its count of frames and its status, in one line. 1 while the display still has the link: the clock
// and the symbols on every lane.
bool sums(unsigned n, const char *what, uint32_t value)
{
    Port &p = g->port[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    uint8_t count = 0, sum[6] = {}, status[6] = {};
    char text[2 * 6 + 1] = "";
    const bool read = get(io, p, 0x246, &count, 1) && get(io, p, 0x240, sum, 6) && get(io, p, 0x202, status, 6);
    hex(text, status, 6);
    IOLog("Surface DP: port %u: %s %x: the display's sums red %02x%02x green %02x%02x blue %02x%02x, its count %x, its status %s%s; controller %x\n", n, what, value, sum[1], sum[0], sum[3],
          sum[2], sum[5], sum[4], count, text, read ? "" : " (NOT read)", g->controller[n].read(kReady, &p.faults));
    return read && surface_dp_equalized(status, p.width);
}
// The same once a second for so many seconds, or until the display has lost the link.
bool hold(unsigned n, const char *what, uint32_t value, unsigned seconds)
{
    bool has = true;
    for (unsigned k = 0; k < seconds && has; ++k) {
        IOSleep(1000);
        has = sums(n, what, value);
    }
    if (!has) IOLog("Surface DP: port %u: the display has LOST the link (%s %x)\n", n, what, value);
    return has;
}
// Sixteen of the display's registers, as a line.
void registers(unsigned n, uint32_t from)
{
    Port &p = g->port[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    uint8_t bytes[16] = {};
    char text[2 * 16 + 1];
    if (!get(io, p, from, bytes, 16)) {
        IOLog("Surface DP: port %u: the display's registers at %x: not read\n", n, from);
        return;
    }
    hex(text, bytes, 16);
    IOLog("Surface DP: port %u: the display's registers at %x: %s\n", n, from, text);
}
// Build 67522b4 on the device (2026-12-31) answered the first question: the display's sums over a frame are not those of a black one
// (pattern 100: red 079b, green 1a52, blue 8bbd; pattern 2: 66e1, 8f92, 8f92), it counts frames, and it is in step. So a picture
// with colours in it arrives, and the screen is dark all the same. Five seconds on, with pattern 1 just set, the display had lost the
// link on every lane, and nothing after that was tested. Whether pattern 1 did that or the display lets go by itself after some
// seconds is not known. So now: the first pattern is held for twelve seconds with a look each second; pattern 1 is left out; a
// pattern or a guess after which the link is lost ends its round, and the caller sets the picture up again for the next round.
// 1 while the display has the link.
bool explore(unsigned n)
{
    Port &p = g->port[n];
    const Window &d = g->controller[n], &c = g->dispcc;
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    uint32_t faults = 0;
    blocks(n ? "port 1" : "port 0", d, true, true, &p.faults);
    bool runs = g->panel.at != nullptr && !g->looked;
    for (const uint32_t clock : kPanelClocks) runs = runs && !(c.read(clock, &faults) >> 31);
    if (runs && !faults) {
        g->looked = true;
        blocks("the built-in panel's controller", g->panel, true, true, &faults);
    } else if (!g->looked) IOLog("Surface DP: the built-in panel's controller is not read: one of its clocks is off or not readable (%u)\n", faults);
    // What else the display says of itself: compression and error correction, its state, its longer lists, who it is, power.
    static const uint16_t places[9] = {0x060, 0x090, 0x200, 0x2000, 0x2210, 0x300, 0x400, 0x600, 0x700};
    for (const uint16_t place : places) registers(n, place);

    const uint8_t on = 1;
    uint8_t can = 0;
    const bool asked = get(io, p, 0x246, &can, 1), counting = put(io, p, 0x270, &on, 1);
    IOLog("Surface DP: port %u: the display's own sums of a frame: %s (%x), switched on: %u\n", n, !asked ? "not read" : can & 0x20 ? "it has them" : "it says it has none", can, unsigned(counting));
    bool has = hold(n, "pattern", 0x100, 12);
    static const uint16_t kinds[7] = {0x002, 0x004, 0x008, 0x010, 0x020, 0x040, 0x080};
    d.write(kPicture + 0x70, 0x00ffffff, &p.faults);        // the first value of a colour, for the pattern of one colour
    for (unsigned k = 0; k < 7 && has; ++k) {
        d.write(kPicture + 0x60, kinds[k], &p.faults);
        has = hold(n, "pattern", kinds[k], 3);
    }
    if (has) d.write(kPicture + 0x60, 0x100, &p.faults);
    return has;
}
// Where the firmware's setting of the built-in panel's controller differs from ours, tried on ours one at a time and taken back: the
// main link without the update mode, the word after the transfer unit at 1 (the firmware has it so; Linux does not name it), bit 19
// of the link's setup (the same). Then the generator's switch off and on. 1 while the display has the link.
bool guesses(unsigned n)
{
    Port &p = g->port[n];
    const Window &d = g->controller[n];
    const uint32_t link = d.read(kMainLink, &p.faults), setup = d.read(kConfiguration, &p.faults), after = d.read(kMainLink + 0x50, &p.faults);
    d.write(kMainLink, link & ~(3u << 23), &p.faults);
    bool has = hold(n, "main link without the update mode", link & ~(3u << 23), 3);
    d.write(kMainLink, link, &p.faults);
    if (!has) return false;
    d.write(kMainLink + 0x50, 1, &p.faults);
    has = hold(n, "the word after the transfer unit", 1, 3);
    d.write(kMainLink + 0x50, after, &p.faults);
    if (!has) return false;
    d.write(kConfiguration, setup | 1u << 19, &p.faults);
    has = hold(n, "setup with bit 19", setup | 1u << 19, 3);
    d.write(kConfiguration, setup, &p.faults);
    if (!has) return false;
    // Where the stream's timing comes from: a display that stays in step with the generator's switch off is not fed by it.
    d.write(kPicture + 0x00, 0, &p.faults);
    has = hold(n, "generator switched off, its timing on", 0, 2);
    d.write(kPicture + 0x00, 1, &p.faults);
    return has && hold(n, "as it stays, pattern", 0x100, 2);
}

void show(unsigned n, const struct surface_typec_plan &plan)
{
    Port &p = g->port[n];
    if (plan.lanes != 4) {
        IOLog("Surface DP: port %u: the display shares the lanes with USB 3 (%u lanes): a picture on shared lanes is not written yet\n", n, plan.lanes);
        return;
    }
    if (!p.pictures || p.picture[0].interlaced) {
        IOLog("Surface DP: port %u: no preferred picture this can send (%u named): nothing shown\n", n, p.pictures);
        return;
    }
    // The small picture: the largest the display itself names up to 300 MHz (build c1fcf88: this display does not take 1920 x 1080
    // in another timing than its own); 1920 x 1080 at 60 Hz as every display knows it for one that names none.
    surface_dp_picture small = kPlain;
    uint32_t best = 0;
    for (unsigned k = 1; k < p.pictures; ++k) {
        const surface_dp_picture &m = p.picture[k];
        if (m.interlaced || m.pixel_khz > 300000 || m.pixel_khz <= best || m.width < 1024) continue;
        best = m.pixel_khz;
        small = m;
    }
    const struct { const surface_dp_picture *picture; bool wide; } settings[3] = {{&p.picture[0], false}, {&p.picture[0], true}, {&small, false}};
    const int only = surface_dp_try;
    unsigned stays = 3;
    p.watched = 0;
    for (unsigned k = 0; k < 3 && stays == 3; ++k) {
        if (only >= 1 && only <= 3 && static_cast<unsigned>(only) != k + 1) continue;
        IOLog("Surface DP: port %u: setting %u of 3%s\n", n, k + 1, only >= 1 && only <= 3 ? ", the one asked for" : "");
        const bool sends = light(n, plan, *settings[k].picture, settings[k].wide);
        const bool in = sends && received(n, 3000);
        if (in || (only >= 1 && only <= 3)) {
            p.lit = sends;
            IOLog("Surface DP: port %u: setting %u %s\n", n, k + 1, in ? "stays: the display receives a picture" : sends ? "stays as asked; the display does not report a picture" : "did not come up");
            if (!sends) {
                down(n, true);
                return;
            }
            stays = k;
            break;
        }
        if (sends) IOSleep(1000);                           // four seconds in all, for the eye
        down(n, true);
    }
    if (stays == 3) {
        IOLog("Surface DP: port %u: the display reported a picture for none of the three: the first is set up again and left\n", n);
        stays = 0;
        p.lit = light(n, plan, p.picture[0], false);
        if (p.lit) (void)received(n, 1000);
        else {
            down(n, true);
            return;
        }
    }
    // What is in the picture, in two rounds; after a round in which the display lost the link the picture is set up again.
    for (unsigned round = 0; round < 2; ++round) {
        if (round ? guesses(n) : explore(n)) continue;
        down(n, true);
        IOLog("Surface DP: port %u: the picture is set up again\n", n);
        p.lit = light(n, plan, *settings[stays].picture, settings[stays].wide);
        if (!p.lit) {
            down(n, true);
            return;
        }
        (void)received(n, 1000);
    }
}

// fresh: a report that has just come (logged and acknowledged); otherwise the last one looked at again after the stage was changed.
void handle(unsigned n, bool fresh)
{
    Port &p = g->port[n];
    const surface_typec_report r = p.report;
    p.waiting = p.again = false;
    if (fresh) {
        static const char *const way[] = {"normal", "reversed", "no plug"}, *const use[] = {"nothing", "USB 3", "DisplayPort on 4 lanes", "USB 3 and DisplayPort on 2 lanes each", "a tunnel"};
        IOLog("Surface DP: port %u report %u: plug %s, lanes carry %s (%u), mode %04x%s, pin assignment %c, display %s%s\n", n, p.reports, way[r.orientation],
              r.lanes_use < 5 ? use[r.lanes_use] : "?", r.lanes_use, r.mode, r.display ? " (DisplayPort)" : "", r.pin ? r.pin : '-', r.sink ? "there" : "not there",
              r.attention ? ", asks to be looked at" : "");
        uint8_t answer[SURFACE_TYPEC_REQUEST_BYTES];
        if (!send(answer, surface_typec_acknowledge(answer, static_cast<uint8_t>(n)))) IOLog("Surface DP: port %u: the report could not be acknowledged\n", n);
    }

    const struct surface_typec_plan plan = surface_typec_plan(&r);
    if (!plan.lanes) {
        if (p.asked) {
            down(n, false);
            surface_usb3_dp_off(n);
            p.asked = p.known = false;
            IOLog("Surface DP: port %u: the display is gone: side-channel circuit off\n", n);
        }
        return;
    }
    if (p.asked || surface_dp_stage < 2) return;
    const unsigned disk = surface_usb_disk_controller();
    if (disk == SURFACE_TYPEC_PORTS || n == disk) {                     // 3: a start from the internal disk, on no port
        IOLog("Surface DP: port %u: %s: its PHY is not touched, the display is not asked\n", n, n == disk ? "it carries the system disk" : "which port the system disk is on is not known");
        return;
    }
    if (ask(n, plan) && surface_dp_stage >= 3) show(n, plan);
}

void body(void *, wait_result_t)
{
    IOSleep(20000);                                         // the desktop first
    SURFACE_DP_NEXT("mapping the registers and the shared memory (nothing is read yet)");
    g = static_cast<Dp *>(IOMallocZero(sizeof(Dp)));
    if (!g || !g->smem.open(kSmem, kSmemBytes) || !g->mutex.open(kMutex, 0x1000) || !g->bell.open(kIpcc, 0x1000) || !g->dispcc.open(kDispcc, 0x10000) ||
        !g->controller[0].open(kController[0], 0x3000) || !g->controller[1].open(kController[1], 0x3000) || !g->panel.open(kPanel, 0x3000)) {
        IOLog("Surface DP: registers or shared memory cannot be mapped: not started\n");
        thread_terminate(current_thread());
    }
    g->walked = 0x1f;
    census();
    SURFACE_DP_NEXT("the shared memory with the control processor: its table is read and two items are made for the link");

    g->memory = {g->smem.at, static_cast<uint32_t>(kSmemBytes)};
    const int partition = qcom_smem_partition(&g->memory, QCOM_SMEM_HOST_APPS, kHost, &g->shared);
    uint32_t bytes = 0;
    if (partition || !make(kLinkWords, 32) || !make(kLinkOut, 0x4000)) {
        IOLog("Surface DP: no shared memory with the control processor (%d): the ports' reports cannot be had\n", partition);
        thread_terminate(current_thread());
    }
    volatile uint32_t *words = reinterpret_cast<volatile uint32_t *>(item(kLinkWords));
    volatile uint8_t *out = item(kLinkOut, &bytes);
    if (!words || !out) {
        IOLog("Surface DP: the link's shared memory is not there after making it\n");
        thread_terminate(current_thread());
    }
    IOLog("Surface DP: next: opening the link to the control processor, with its doorbell (its side of the link %s)\n", item(kLinkIn) ? "is there" : "is not made yet");
    const QcomGlinkFifo tx = {&words[1], &words[0], out, bytes}, rx = {&words[3], &words[2], nullptr, 0};
    qcom_glink_init(&g->link, tx, rx, ring, nullptr);
    static const QcomGlinkClient client = {channelState, channelIn};
    g->channel = qcom_glink_channel(&g->link, SURFACE_TYPEC_CHANNEL, kIntentBytes, kIntents, g->store, &client, nullptr, 0);
    bool alive = g->channel != nullptr;
    for (unsigned n = 0; alive && !g->up && n < 2000; ++n) {     // 20 seconds
        alive = turn();
        IOSleep(10);
    }
    IOLog("Surface DP: link: alive=%u version=%u channel=%u messages=%u/%u; other channels the processor offers: %s\n", unsigned(alive), g->link.version_agreed, unsigned(g->up),
          g->link.rx_messages, g->link.tx_messages, g->link.unknown_names);
    if (!alive || !g->up) thread_terminate(current_thread());

    uint8_t request[SURFACE_TYPEC_REQUEST_BYTES];
    const bool asked = send(request, surface_typec_enable(request));
    IOLog("Surface DP: reports switched on: %s\n", asked ? "asked" : "the request could not be sent");
    if (!asked) thread_terminate(current_thread());

    uint32_t turns = 0;
    int stage = surface_dp_stage, only = surface_dp_try;
    for (;;) {
        IOSleep(100);
        if (!turn()) {
            IOLog("Surface DP: the link to the control processor is broken: stopped (messages %u/%u)\n", g->link.rx_messages, g->link.tx_messages);
            break;
        }
        for (unsigned n = 0; n < SURFACE_TYPEC_PORTS; ++n) {
            if (g->port[n].waiting) handle(n, true);
            else if (g->port[n].again) handle(n, false);
        }
        if (surface_dp_stage != stage || surface_dp_try != only) {      // switched while running: a display already there is asked now, from the start
            IOLog("Surface DP: stage %d, was %d; setting %d, was %d\n", surface_dp_stage, stage, surface_dp_try, only);
            stage = surface_dp_stage;
            only = surface_dp_try;
            for (unsigned n = 0; n < SURFACE_TYPEC_PORTS; ++n) {
                Port &p = g->port[n];
                if (p.asked) {
                    down(n, false);
                    surface_usb3_dp_off(n);
                    p.asked = p.known = false;
                }
                p.again = stage >= 2 && p.reported;
            }
        }
        ++turns;
        // While a picture stays: the display's state every ten seconds, for three minutes. Does it keep the link?
        for (unsigned n = 0; n < SURFACE_TYPEC_PORTS && turns % 100 == 0; ++n) {
            Port &p = g->port[n];
            if (!p.lit || p.watched >= 18) continue;
            ++p.watched;
            (void)sums(n, "staying, look", p.watched);
        }
        if (turns == 600 || turns == 1800)                  // a minute and three minutes on: whether anything came at all
            IOLog("Surface DP: after %u minutes: reports %u and %u, other messages %u, malformed %u, sent %u, not sent %u, link messages %u/%u\n", turns / 600, g->port[0].reports,
                  g->port[1].reports, g->others, g->malformed, g->sent, g->unsent, g->link.rx_messages, g->link.tx_messages);
    }
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void surface_dp_probe(void)
{
    const unsigned wanted = surfaceSwitch("dp");
    if (!wanted) return;
    surface_dp_stage = wanted > 3 ? 3 : static_cast<int>(wanted);
    surface_dp_try = static_cast<int>(surfaceSwitch("dptry", 0));
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
