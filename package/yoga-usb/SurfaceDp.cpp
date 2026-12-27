// SPDX-License-Identifier: BSD-2-Clause-Patent
// An external display on a USB-C port of the Surface Pro 12-inch 2nd Edition: the first two of four stages (branch optim, 2026-12-24).
//
//   1  Listen. The ports are run by the power firmware on the SoC's control processor. This opens the message link to it, switches
//      its reports on and acknowledges each: which way round a plug is, and whether the lanes carry USB 3, DisplayPort or both
//      (surface_typec.h). Every report is logged. Nothing of the display hardware is written.
//   2  Ask the display. When a port reports a display, DisplayPort's side channel is brought up on that port (its clock, the PHY's
//      side-channel circuit, the controller's channel) and the display's abilities and identity are read and logged
//      (surface_dp_aux.h, surface_dp_sink.h). The lanes stay off: no picture yet.
//   3  (not written) The lanes: PLL, link training, the controller's own test picture on the display.
//   4  (not written) A second picture from the display processor, and macOS told of a second display.
//
// surface-dp=N (or dp:N in surface-on) chooses how far it goes at the start, 0 is off and nothing here runs;
// sudo sysctl kern.surface_dp=N changes it while the system runs (below 2: reports are still logged and acknowledged, no display is asked).
//
// What is not touched, ever: the port the system disk is on (its PHY carries the disk); the built-in panel's controller, clocks and
// interrupt enables (the two controllers here are the USB-C ports' own, mdss_dp0 and mdss_dp1 of Linux glymur.dtsi; the panel is on
// mdss_dp3); the USB controller of the port.
//
// Polled on one thread, a tenth of a second apart, no interrupts. Addresses: Linux glymur.dtsi (mdss_dp0/1, dispcc, ipcc, the
// control processor's glink-edge with remote-pid 19) and glymur-ipcc.h; clock offsets: dispcc-glymur.c. The order of the steps after
// Linux's drivers/gpu/drm/msm/dp and the OPPO Pad Mini port's Opd2515Dp.cpp (BSD-2-Clause-Patent), which runs the same controller
// family polled. The message link is UniXNU-sheng's QcomGlink and QcomSmem, as SurfaceAudio.cpp uses them for the audio processor.
#include "SurfaceSwitch.h"
#include "SurfaceUsb3.h"
#include "surface_dp_aux.h"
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
};
struct Dp {
    Window smem, mutex, bell, dispcc, controller[SURFACE_TYPEC_PORTS];
    QcomSmem memory;
    QcomSmemPartition shared;
    QcomGlink link;
    QcomGlinkChannel *channel;
    bool up;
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

// ---- stage 1: what is there, read only ------------------------------------------------------------------------------------------------
// Build cad920f, entry "tune" (perf:3 and dp:2), two starts: no desktop, the machine restarted by itself 21 to 22 s after the kernel's start, with no
// panic and no line of this file in the log. This thread's first step comes 20 s after the display driver's start, so the first thing it
// touches is the likely cause, and which one that is cannot be told: a line written just before the restart is not yet on the disk (the
// log is saved every 2 s). So each kind of access is announced first and then waited for 5 s: the last "next:" line in the log names it.
#define SURFACE_DP_NEXT(words) do { IOLog("Surface DP: next: " words "\n"); IOSleep(5000); } while (0)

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

void ask(unsigned n, const struct surface_typec_plan &plan)
{
    Port &p = g->port[n];
    const Window &c = g->dispcc;
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    p.faults = 0;
    p.count = {};
    IOLog("Surface DP: port %u: asking the display (%u lanes, plug %s)\n", n, plan.lanes, plan.reversed ? "reversed" : "normal");
    IOSleep(2200);                                          // the line above is on the disk before the first write

    uint32_t faults = 0;
    const uint32_t bus = c.read(kBusClock, &faults);
    if (faults || bus >> 31) {
        IOLog("Surface DP: port %u: the display block's bus clock is off (%x): nothing done\n", n, bus);
        return;
    }
    // A controller that drives lanes is somebody's picture (the built-in panel has its own controller, so this is not expected): the
    // steps below reset the controller, so it is left alone.
    // Its link block answers only while the link's clocks run (census above tells what a read without them did), and without them no
    // lanes are driven: so the clocks are asked first.
    const bool linkOn = !(c.read(kLinkClock[n], &faults) >> 31) && !(c.read(kLinkBusClock[n], &faults) >> 31) && !(c.read(kAuxClock[n], &faults) >> 31);
    const uint32_t running = linkOn && !faults ? g->controller[n].read(kMainLink, &faults) : 0;
    if (faults || (running & 1)) {
        IOLog("Surface DP: port %u: the controller is driving lanes or is not readable (main link %x): nothing done\n", n, running);
        return;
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
        return;
    }

    surface_dp_aux_phy_reset(&io);
    unsigned cold = 0;
    const int phy = surface_usb3_dp_aux(n, plan.reversed, plan.lanes, &cold);
    surface_usb3_dp_describe(n, phy ? "not set up" : cold ? "set up from reset" : "set up beside what ran");
    if (phy || p.faults) {
        IOLog("Surface DP: port %u: the PHY's side-channel part was not set up (step %d, %u controller accesses failed)\n", n, phy, p.faults);
        return;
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
        return;
    }
    struct surface_dp_abilities a;
    surface_dp_abilities(dpcd, &a);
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
        return;
    }
    IOLog("Surface DP: port %u: display %s %04x \"%s\", EDID %u.%u, %u x %u cm, %u more block(s)\n", n, e.maker, e.product, e.name, e.version, e.revision, e.width_cm,
          e.height_cm, e.more_blocks);
    if (e.has_picture) {
        const surface_dp_picture &m = e.picture;
        IOLog("Surface DP: port %u: preferred picture %u x %u at %u.%03u Hz%s: pixel clock %u kHz, blank %u/%u, front %u/%u, sync %u/%u (%c/%c)\n", n, m.width, m.height,
              m.refresh_mhz / 1000, m.refresh_mhz % 1000, m.interlaced ? " interlaced" : "", m.pixel_khz, m.h_blank, m.v_blank, m.h_front, m.v_front, m.h_sync, m.v_sync,
              m.h_positive ? '+' : '-', m.v_positive ? '+' : '-');
    }
    IOLog("Surface DP: port %u: side channel totals: requests %u, done %u, later %u, timeouts %u, faults %u, short %u, channel resets %u, accesses failed %u\n", n,
          p.count.requests, p.count.done, p.count.deferred, p.count.timeouts, p.count.faults, p.count.short_answers, p.count.resets, p.faults);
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
            surface_usb3_dp_off(n);
            p.asked = false;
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
    ask(n, plan);
}

void body(void *, wait_result_t)
{
    IOSleep(20000);                                         // the desktop first
    SURFACE_DP_NEXT("mapping the registers and the shared memory (nothing is read yet)");
    g = static_cast<Dp *>(IOMallocZero(sizeof(Dp)));
    if (!g || !g->smem.open(kSmem, kSmemBytes) || !g->mutex.open(kMutex, 0x1000) || !g->bell.open(kIpcc, 0x1000) || !g->dispcc.open(kDispcc, 0x10000) ||
        !g->controller[0].open(kController[0], 0x2000) || !g->controller[1].open(kController[1], 0x2000)) {
        IOLog("Surface DP: registers or shared memory cannot be mapped: not started\n");
        thread_terminate(current_thread());
    }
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
    IOSleep(5000);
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
    int stage = surface_dp_stage;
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
        if (surface_dp_stage != stage) {                    // switched while running: a display already there is asked now
            IOLog("Surface DP: stage %d, was %d\n", surface_dp_stage, stage);
            stage = surface_dp_stage;
            for (unsigned n = 0; n < SURFACE_TYPEC_PORTS; ++n) g->port[n].again = stage >= 2 && g->port[n].reported && !g->port[n].asked;
        }
        ++turns;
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
    surface_dp_stage = wanted > 2 ? 2 : static_cast<int>(wanted);
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
