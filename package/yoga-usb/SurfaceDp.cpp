// SPDX-License-Identifier: BSD-2-Clause-Patent
// An external display on a USB-C port of the Surface Pro 12-inch 2nd Edition: three stages and the first part of the fourth (branch
// optim, 2026-12-24; the third 2026-12-31, on the device 2027-01-01; the fourth's first part 2027-01-01).
//
//   1  Listen. The ports are run by the power firmware on the SoC's control processor. This opens the message link to it, switches
//      its reports on and acknowledges each: which way round a plug is, and whether the lanes carry USB 3, DisplayPort or both
//      (surface_typec.h). Every report is logged. Nothing of the display hardware is written.
//   2  Ask the display. When a port reports a display, DisplayPort's side channel is brought up on that port (its clock, the PHY's
//      side-channel circuit, the controller's channel) and the display's abilities and identity are read and logged
//      (surface_dp_aux.h, surface_dp_sink.h). The lanes stay off: no picture yet.
//   3  The lanes. For a display on all four lanes: the PHY's PLL and lane drivers, the link's clock, link training, the pixel clock,
//      and the controller's own test picture (a chequered pattern). The picture is the controller's: macOS knows nothing of it.
//      Written without the machine at hand: every step says in the log what it is about to do and what came of it.
//      A display that shares the lanes with USB 3 (two lanes each, most docks) gets two lanes (2027-01-01, not run on the device
//      yet): the PHY becomes DisplayPort's alone all the same, so what else is on the dock runs at USB 2. Its picture is the best
//      one two lanes carry: at 8.1 Gbit/s when both ends can, else at what the display knows from the start.
//      On the device (builds c1fcf88, 67522b4, 1cd2d8c, 2026-12-31): the PLL locks, the link trains at once and holds, the Apple
//      Studio Display reports a picture, switches its backlight on and shows none; what arrives changes from frame to frame and
//      comes at half the pace. So now it is measured how fast the controller really sends, and up to five ways of sending are set
//      up one after the other ("what arrives, and how fast", below); the first that gives a whole picture stays.
//      Build 82584c4 (2027-01-01): the owner's display shows the chequered picture, sharp and whole, photographed. What was wrong:
//      at 5.4 Gbit/s this PHY gives the display clock block 675 MHz, half of Linux's number, and this display needs about 100 ms to
//      line the lanes up, more than the standard's six looks. Both are in the code now, and a display gets the picture known to
//      work at once; the five ways with their measuring are for a link rate not measured yet and for kern.surface_dp_try=9.
//   4  A picture from the display processor, and macOS told of a second display. In three parts.
//      The first: a second path of the display processor, of blocks the built-in screen does not use, feeds the controller a
//      picture of one colour ("stage 4, first part", below). On the device with build 8f9c9e2 (2027-01-01): the owner saw the
//      colours in both ways, the interface ran at the picture's rate, the built-in screen was not disturbed.
//      The second, written and not run on the device: a picture from memory ("stage 4, second part", below). The memory is a region
//      below 4 GiB that is not the kernel's and that the I/O memory unit lets the display's stream reach as it stands (the unit is
//      read, never written); a pipe the firmware does not use reads it, set as the firmware's own pipe is; the small picture on one
//      mixer and the preferred one on two.
//      The third is stage 5.
//   5  the display is a second screen of macOS: the preferred picture is set up at once from the first of two buffers in that memory
//      (its bars for a few seconds, so that the display's sums prove it in the log; then black), and SurfaceExternalDisplay.cpp, a second
//      service of macOS's display family, is told of it. macOS's frames are copied into the buffer not being read, and the pipes
//      are told to read that one from the next frame on (surface_dp_screen.h). Before anything of the picture is taken down, macOS
//      is told that the display is gone. When the class was not built, or the picture does not come, stage 4 runs instead.
//      When macOS switches the screen off (its display sleep, the system's sleep), the picture and the link are taken down so that
//      the display sleeps too, and lit again from the buffer macOS named last when it switches the screen on (2027-01-01).
//
// surface-dp=N (or dp:N in surface-on) chooses how far it goes at the start, 0 is off and nothing here runs;
// sudo sysctl kern.surface_dp=N changes it while the system runs (below 2: reports are still logged and acknowledged, no display is asked).
// surface-dptry=N or sudo sysctl kern.surface_dp_try=N: 0 the picture that is known to work, at once; 1 to 5 one of the five ways alone; 8 as
// 0 without the picture from memory (stage 4's first part alone); 9 the five in turn with the measuring (set up again at once).
//
// What is not touched, ever: the port the system disk is on (its PHY carries the disk); the built-in panel's controller, clocks and
// interrupt enables (the two controllers here are the USB-C ports' own, mdss_dp0 and mdss_dp1 of Linux glymur.dtsi; the panel is on
// mdss_dp3, which builds 67522b4 and 1cd2d8c read once to lay its settings beside ours and which is not mapped any more); the USB
// controller of the port. Of the display clock block only the port's own registers are written: its side-channel, link and pixel
// clocks and their sources. No interrupt of the controller is enabled; everything is asked for (of its status words only the bits
// that clear a latched state are written).
//
// Polled on one thread, a tenth of a second apart, no interrupts. Addresses: Linux glymur.dtsi (mdss_dp0/1, dispcc, ipcc, the
// control processor's glink-edge with remote-pid 19) and glymur-ipcc.h; clock offsets: dispcc-glymur.c. The order of the steps after
// Linux's drivers/gpu/drm/msm/dp and the OPPO Pad Mini port's Opd2515Dp.cpp (BSD-2-Clause-Patent), which runs the same controller
// family polled. The message link is UniXNU-sheng's QcomGlink and QcomSmem, as SurfaceAudio.cpp uses them for the audio processor.
#include "SurfaceSwitch.h"
#include "SurfaceUsb3.h"
#include "SurfaceDpTu.h"
#include "SurfaceDpuTables.h"
#include "SurfaceLookTables.h"
#include "surface_dp_aux.h"
#include "surface_dp_link.h"
#include "surface_dp_screen.h"
#include "surface_dp_sink.h"
#include "surface_typec.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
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
uint32_t surface_sleep_display_dark(void);                 // SurfaceSleep.cpp: the built-in panel is dark because the display itself sleeps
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
    uint8_t faster;                     // the link rate's code of its longer list, when that is above abilities' (8.1 Gbit/s), else 0
    struct surface_dp_abilities abilities;
    uint8_t interval, alternate;        // how long it wants between two looks at a training pattern; its scrambler starts the other way
    surface_dp_picture picture[kPictureRoom];       // [0] the preferred one
    unsigned pictures;
    struct surface_dp_identity identity;            // stage 5: who it is, and its identity blocks as it gave them, for macOS
    uint8_t blocks[256];
    uint32_t blockBytes;
    bool lanes, linkClocks, pixelClock, lit;        // the PHY's lanes are up; the controller's clocks run; a picture is being sent
    uint32_t watched;                   // how often the thread has looked at the display's state since the picture stayed
    uint32_t rate;                      // of the trained link
    uint32_t sourceKhz, sourceRate;     // the PHY's pixel clock output as measured here at that link rate (0: not measured, Linux's number is used)
    uint32_t refresh;                   // of the picture now sent, in thousandths of a hertz
    bool fed;                           // stage 4: the picture comes from the display processor's second path
    bool piped, paired;                 // that path has a pipe reading memory; it has two mixers and their merge block
    struct { uint32_t address, stride; bool on, pair; } memory;      // what the next picture of that path reads, when `on`
    unsigned width;                     // its lanes
    unsigned reversed;                  // the plug's way round when the display was asked
};
struct Dp {
    Window smem, mutex, bell, dispcc, controller[SURFACE_TYPEC_PORTS];
    Window dpu;                         // stage 4: the display processor (mdss_mdp), mapped when first used
    bool looked4;                       // stage 4: the display processor has been looked at once
    int reach;                          // may the display block read the picture's memory? 0 not asked, 1 yes, -1 no
    uint64_t contextAt[2];              // the unit's contexts for the display's stream, for their fault status
    uint32_t faultsBefore;              // the faults the unit already held when it was first asked: not this picture's
    volatile uint32_t *canvas;          // the picture's memory, mapped
    bool canvasAsked, copied;           // the memory was tried once; the firmware's pipe was listed once
    uint16_t expect[3];                 // the sums a display makes of the picture now in the memory: red, green, blue
    // Stage 5: the display macOS has as a screen. `up` is changed and the pipes are told of another buffer under gScreenLock.
    struct { bool up, pair, dark, keeping; unsigned port; uint32_t bytes, buffers, faults, told, looks, showing, naps, ticks; surface_dp_picture picture; struct surface_typec_plan plan; surface_dp_screen is; } screen;
    QcomSmem memory;
    QcomSmemPartition shared;
    QcomGlink link;
    QcomGlinkChannel *channel;
    bool up;
    uint32_t walked;                    // stage 3: the kinds of step that have run once; a kind's first run waits until its line is on the disk
    uint8_t store[kIntentBytes * kIntents];
    Port port[SURFACE_TYPEC_PORTS];
    uint32_t others, malformed, sent, unsent;
};
Dp *g;
// Stage 5: who is told of a display that macOS can have, or that is going (SurfaceExternalDisplay.cpp). Set before the thread runs.
IOLock *gScreenLock;
surface_dp_screen_watcher gWatcher;
void *gWatcherCtx;
// The display's own sleep (pmset displaysleepnow, the system on its way to sleep). macOS tells the family of it ("request_power_change ...
// powerstate 0") and the class of the second screen never hears: no power state came in any of builds 41acc4f and 150476c, the screen got
// a black picture and stayed lit (the display's sums 0, its link in step; the owner: "the screen did not go out" with the cover closed).
// What is heard is the built-in panel's brightness of nothing (SurfaceSleep.cpp), at the same moment: the second screen follows that, once
// it has held for three looks, and comes back with it. gDarkLooks: how many looks it has held. gRelit: tries after one that did not light.
unsigned gDarkLooks, gRelit;
volatile int gScreenAwake = 1;          // what macOS last asked of its screen (surface_dp_screen_power): the thread follows it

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
    p.faster = 0;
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
    // Stage 3: the PHY becomes DisplayPort's alone and is set up from reset for that, as Linux does when what the lanes carry
    // changes. USB 3 on this port is refused until the display is gone (USB 2 goes on: the display's own hub). With two lanes for
    // the display (a dock) as well: the first two DisplayPort lanes lie on the same wires either way, and the other two, which the
    // dock would use for USB 3, stay silent, so that its hub runs at USB 2. USB 3 beside a display is not written yet.
    if (surface_dp_stage >= 3) {
        surface_usb3_dp_take(n);
        IOLog("Surface DP: port %u: %s: the PHY is taken from USB 3\n", n, plan.lanes == 4 ? "all four lanes are the display's" : "two lanes are the display's, the dock's other devices run at USB 2");
    }
    unsigned cold = 0;
    const int phy = surface_usb3_dp_aux(n, plan.reversed, surface_dp_stage >= 3 ? 4 : plan.lanes, &cold);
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
        if (b.valid && b.rate > a.rate && b.lanes >= a.lanes) p.faster = b.rate;
    }
    if (!surface_dp_aux(&io, &p.count, 1, 1, 0x200, state, 8, 8)) {
        hex(text, state, 8);
        IOLog("Surface DP: port %u: its state (sink count, service request, lane status): %s\n", n, text);
    }

    // A dock or an adapter in between says so, and what it is: maker's number, its name (six characters), and its first output.
    if (dpcd[5] & 1) {
        uint8_t branch[16] = {}, output[8] = {}, streams = 0;
        const bool told = !surface_dp_aux(&io, &p.count, 1, 1, 0x500, branch, 12, 12);
        (void)surface_dp_aux(&io, &p.count, 1, 1, 0x080, output, 4, 4);
        (void)surface_dp_aux(&io, &p.count, 1, 1, 0x021, &streams, 1, 1);
        char name[7] = {};
        for (unsigned i = 0; i < 6 && branch[3 + i] >= 0x20 && branch[3 + i] < 0x7f; ++i) name[i] = static_cast<char>(branch[3 + i]);
        static const char *const kind[8] = {"DisplayPort", "VGA", "DVI", "HDMI", "another", "DisplayPort or HDMI", "wireless", "unknown"};
        IOLog("Surface DP: port %u: a dock or adapter is in between: %s %02x%02x%02x \"%s\", hardware %x, firmware %x.%x; outputs %u, the first %s (%02x %02x %02x %02x); several streams %u\n", n,
              told ? "maker" : "maker not read", branch[0], branch[1], branch[2], name, branch[9], branch[10], branch[11], dpcd[7] & 15, kind[output[0] & 7], output[0], output[1],
              output[2], output[3], streams & 1);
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
    p.identity = e;
    memcpy(p.blocks, block, 128);
    p.blockBytes = 128;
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
            uint8_t sum = 0;
            for (const uint8_t byte : block) sum = static_cast<uint8_t>(sum + byte);
            if (!sum) {
                memcpy(p.blocks + 128, block, 128);
                p.blockBytes = 256;
            }
            count = surface_dp_pictures(block, 1, named, kPictureRoom);
            for (unsigned i = 0; i < count && p.pictures < kPictureRoom; ++i) p.picture[p.pictures++] = named[i];
            count = surface_dp_numbered(block, named, kPictureRoom);
            for (unsigned i = 0; i < count && p.pictures < kPictureRoom; ++i) {
                bool there = false;
                for (unsigned j = 0; j < p.pictures; ++j) there = there || (p.picture[j].width == named[i].width && p.picture[j].pixel_khz == named[i].pixel_khz);
                if (!there) p.picture[p.pictures++] = named[i];
            }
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
// Which pictures are sent and in what ways: "what arrives, and how fast", below.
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

// How long the display is given to find the symbols and line the lanes up. The standard's six looks were not enough for the owner's
// display (builds c1fcf88 to ae88bae, 2026-12-31): with its 16 ms between looks, every training that passed, fourteen of them, passed
// 106 to 109 ms after the link's clock was switched on, which is the sixth and last look, and the two plug-ins that failed had the
// clock on every lane and at that last look either one lane's symbols missing ('777380002222') or all four there and not yet lined
// up ('777780002222'). The plug's way round had nothing to do with it: each way has passed and each has failed. The display is not
// done in under 90 ms and sometimes not in 105. So the looks go on while the clock holds on every lane, up to kEqualLooks of them
// (about 0.6 s here), and the caller sets the same link up again before it gives lanes or speed away.
constexpr unsigned kEqualLooks = 36;
// One training of the link as the standard has it: the display finds the clock on every lane (pattern 1), then the symbols (pattern
// 4, 3 or 2, the best it knows), each with the drive level and emphasis it asks for.
int train(unsigned n, const surface_dp_aux_io &io, uint32_t rate, unsigned lanes, uint8_t status[6], uint8_t *swing, uint8_t *emphasis, unsigned *second, unsigned *looks)
{
    Port &p = g->port[n];
    const Window &d = g->controller[n];
    const uint32_t interval = p.interval & 0x7f;
    const uint32_t clockWait = p.abilities.revision >= 0x14 || !interval ? 100 : interval * 4000, equalWait = interval ? interval * 4000 : 400;
    uint8_t v = 0, e = 0, set = 0x21;                       // pattern 1, not scrambled
    *swing = *emphasis = 0;
    *second = *looks = 0;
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
    for (unsigned k = 0; k < kEqualLooks; ++k) {
        ioWait(nullptr, equalWait);
        if (!get(io, p, 0x202, status, 6)) return kNoChannel;
        *looks = k + 1;
        if (surface_dp_equalized(status, lanes)) return kTrained;
        if (!surface_dp_clock_locked(status, lanes)) return kNotEqual;      // the clock lost again: more looks do not bring it back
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

void starve(unsigned n);

// All of stage 3 off again, in Linux's order (msm_dp_ctrl_off_link): the picture, what the controller sends, the controller's reset, its
// clocks, the PLL. stay: the display is still there and is asked again. Powering the PLL down takes the PHY's side-channel circuit
// down with it (Linux: "aux channel down, reinit phy" in msm_dp_ctrl_deinitialize_mainlink), so both halves of the side channel are
// set up again: the controller's after its reset, the PHY's after the PLL is off.
// Stage 5: macOS is told that its screen's display is going, and has ended its frames for it, before anything is taken down.
void screenGone(unsigned n)
{
    if (!gScreenLock || !g->screen.up || g->screen.port != n || g->screen.keeping) return;
    IOLockLock(gScreenLock);
    g->screen.up = false;
    g->screen.dark = false;
    const surface_dp_screen_watcher watcher = gWatcher;
    void *const ctx = gWatcherCtx;
    IOLockUnlock(gScreenLock);
    IOLog("Surface DP: port %u: macOS is told that its screen's display is going (buffers it asked for %u, accesses failed %u)\n", n, g->screen.told, g->screen.faults);
    if (watcher) watcher(0, ctx);
}

void down(unsigned n, bool stay)
{
    Port &p = g->port[n];
    const Window &d = g->controller[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    uint32_t faults = 0;
    screenGone(n);
    if (!p.lanes && !p.linkClocks && !p.pixelClock) return;
    if (p.pixelClock && p.fed) starve(n);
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
    p.lanes = p.linkClocks = p.pixelClock = p.lit = p.fed = p.piped = p.paired = false;
}

// One setting set up from the PLL to the picture. 1 when the controller says it sends the picture; what the display says of it is
// the caller's to ask. On 0 whatever was switched on is still on: down() follows.
bool feed(unsigned n, const surface_dp_picture &m, bool wide);
bool light(unsigned n, const struct surface_typec_plan &plan, const surface_dp_picture &m, bool wide, bool halved, bool fed)
{
    Port &p = g->port[n];
    const Window &c = g->dispcc, &d = g->controller[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    const struct surface_dp_abilities &a = p.abilities;
    const uint32_t highest = surface_dp_rate_of(a.rate);
    uint32_t rate = highest, faults = 0;
    unsigned lanes = a.lanes < plan.lanes ? a.lanes : plan.lanes, second = 0, looks = 0, again = 0;
    uint8_t status[6] = {}, swing = 0, emphasis = 0;
    const uint8_t none = 0, wake = 1;
    char text[2 * 6 + 1];
    int how = kNoChannel;
    static const char *const came[] = {"trained", "the display did not find the clock", "the display found the clock and not the symbols", "the controller did not send the pattern",
                                       "the side channel or the PHY's drive setting failed"};

    IOLog("Surface DP: port %u: a picture of %u x %u at %u.%03u Hz, pixel clock %u kHz (blank %u/%u, front %u/%u, sync %u/%u)%s%s; the link: up to %u lanes at %u.%02u Gbit/s\n", n,
          m.width, m.height, m.refresh_mhz / 1000, m.refresh_mhz % 1000, m.pixel_khz, m.h_blank, m.v_blank, m.h_front, m.v_front, m.h_sync, m.v_sync,
          wide ? ", two pixels a clock tick" : "", fed ? ", from the display processor" : halved ? ", the generator counts half the widths" : "", lanes, highest / 100, highest % 100);
    if (!highest || !surface_dp_fits(m.pixel_khz, rate, lanes)) {
        IOLog("Surface DP: port %u: the link cannot carry this picture: not tried\n", n);
        return false;
    }
    bool woken = false;                                     // one that sleeps may not answer at once: up to half a second
    for (unsigned asked = 0; asked < 10 && !(woken = put(io, p, 0x600, &wake, 1)); ++asked) IOSleep(50);
    if (!woken) IOLog("Surface DP: port %u: the display could not be told to wake\n", n);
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
        how = told ? train(n, io, rate, lanes, status, &swing, &emphasis, &second, &looks) : kNoChannel;
        d.write(kState, 0, &p.faults);
        hex(text, status, 6);
        IOLog("Surface DP: port %u: try %u, %u lanes at %u.%02u Gbit/s: %s; drive level %u, emphasis %u, second pattern %u at %u looks; the display's status %s; controller %x, levels %x\n",
              n, round, lanes, rate / 100, rate % 100, told ? came[how] : "the display could not be told the link's setting", swing, emphasis, second, looks, text,
              d.read(kReady, &p.faults), d.read(kLevels, &p.faults));
        if (how == kTrained) break;
        (void)put(io, p, 0x102, &none, 1);
        if (how == kNotEqual && again < 2) {                // the clock was found: the same link once more, twice at most, before anything is given away
            ++again;
            IOLog("Surface DP: port %u: the same link is set up again (%u of 2)\n", n, again);
            --round;
            rest(n);
            continue;
        }
        again = 0;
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
    // The PHY's output the divider works on: Linux's number for this link rate, or what pace() measured here. The stream's clock words
    // say how fast the picture is against the link, whatever the divider had to be set to for it: Linux's number on both sides.
    // At 5.4 Gbit/s it has been measured on this machine and the picture stands with it (build 82584c4, photographed): half.
    const uint32_t nominal = surface_usb3_dp_pixel_source(rate);
    if (!(p.sourceKhz && p.sourceRate == rate) && rate == 540 && surface_dp_try != 9) {      // 9: it is measured anew
        p.sourceKhz = nominal / 2;
        p.sourceRate = rate;
    }
    const uint32_t source = p.sourceKhz && p.sourceRate == rate ? p.sourceKhz : nominal;
    const uint32_t tick = wide ? m.pixel_khz / 2 : m.pixel_khz;
    if (!source || tick > source) {
        IOLog("Surface DP: port %u: a pixel clock of %u kHz cannot be had from the PHY's %u kHz: not tried\n", n, tick, source);
        return false;
    }
    struct surface_dp_clock k, stream;
    surface_dp_pixel_clock(tick, source, &k);
    surface_dp_pixel_clock(m.pixel_khz, nominal, &stream);
    if (k.divided) {
        c.write(kPixelSource[n] + 8, k.m_reg, &faults);
        c.write(kPixelSource[n] + 0xc, k.n_reg, &faults);
        c.write(kPixelSource[n] + 0x10, k.d_reg, &faults);
    }
    c.write(kPixelSource[n] + 4, (c.read(kPixelSource[n] + 4, &faults) & ~0x371fu) | kPixelSelect[n] << 8 | (k.divided ? 0x2000u : 0), &faults);
    const bool taken = takeOver(kPixelSource[n], &faults);
    const bool runs = taken && gate(kPixelClock[n], true, &faults);
    IOLog("Surface DP: port %u: pixel clock %u kHz = %u kHz * %u / %u%s: source %x,%x %s; clock %x %s (%u not read)\n", n, tick, source, k.m, k.n,
          source != nominal ? " (the PHY's output as measured here, not Linux's number)" : "", c.read(kPixelSource[n], &faults), c.read(kPixelSource[n] + 4, &faults),
          taken ? "taken over" : "NOT taken over", c.read(kPixelClock[n], &faults), runs ? "runs" : "does NOT run", faults);
    if (!runs || faults) {
        gate(kPixelClock[n], false, &faults);
        return false;
    }
    p.pixelClock = true;

    SURFACE_DP_STEP(n, 4, "the controller's picture block: timing and the test picture");
    // The link is told the picture as it is. The picture block's own generator counts clock ticks: with two pixels a tick it is given
    // half of every width, as Linux gives the display processor's timing generator for DisplayPort on the wide path
    // (dpu_encoder_phys_vid.c, drm_mode_to_intf_timing_params) and as the firmware has set the one of the built-in panel.
    struct surface_dp_timing t, own;
    surface_dp_timing(&m, &t);
    surface_dp_picture counted = m;
    if (halved) {
        counted.width /= 2;
        counted.h_blank /= 2;
        counted.h_front /= 2;
        counted.h_sync /= 2;
    }
    surface_dp_timing(&counted, &own);
    uint32_t mvid = 0, nvid = 0, unit[3] = {};
    surface_dp_stream_clock(&stream, rate, nominal, 0, &mvid, &nvid);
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
    if (fed) {
        // The picture comes from the display processor: the picture block's own generator and timing stay off, and the second path
        // is set up and running before the controller is told to send.
        d.write(kPicture + 0x60, 0, &p.faults);
        d.write(kPicture + 0x00, 0, &p.faults);
        d.write(kPicture + 0x10, 0, &p.faults);
        if (!feed(n, m, wide)) return false;
    } else {
        // The picture block's own timing and its chequered pattern, 8 bits a colour, red green blue.
        d.write(kPicture + 0x18, own.hsync_ctl, &p.faults);
        d.write(kPicture + 0x1c, own.vsync_period, &p.faults);
        d.write(kPicture + 0x24, own.vsync_pulse, &p.faults);
        d.write(kPicture + 0x20, 0, &p.faults);
        d.write(kPicture + 0x28, 0, &p.faults);
        d.write(kPicture + 0x4c, own.display_hctl, &p.faults);
        d.write(kPicture + 0x50, 0, &p.faults);
        d.write(kPicture + 0x2c, own.v_start, &p.faults);
        d.write(kPicture + 0x34, own.v_end, &p.faults);
        for (uint32_t at = 0x30; at <= 0x48; at += 4) if (at != 0x34) d.write(kPicture + at, 0, &p.faults);
        d.write(kPicture + 0x58, 0, &p.faults);
        d.write(kPicture + 0x60, 0x100, &p.faults);
        d.write(kPicture + 0x64, 0x5, &p.faults);
        d.write(kPicture + 0x00, 1, &p.faults);
        d.write(kPicture + 0x10, 1, &p.faults);
    }
    p.refresh = m.refresh_mhz;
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

// ---- what arrives, and how fast (2026-12-31, after builds c1fcf88, 67522b4 and 1cd2d8c on the device) ---------------------------------
// What the device has shown so far, with the preferred picture (3840 x 2160 at 60 Hz), one pixel a clock tick:
//   the link trains at once and holds for as long as the picture is sent (ten minutes in 1cd2d8c); the display says it is in step
//   with a picture, and since 1cd2d8c, where the picture comes within a second of the plug, it switches its backlight on;
//   its screen shows no picture. Its own sums over the red, green and blue of a frame (registers 0x240 to 0x246, the standard's
//   test of a picture) are not those of a black frame and are different at every look, whatever the generator's pattern, also for
//   the patterns of one colour: what arrives changes from frame to frame, which a picture that stands still does not;
//   its count of frames goes up by thirty in a second, not sixty;
//   none of the differences to the firmware's setting of the built-in panel's controller changes any of that (the main link's update
//   mode, the word after the transfer unit, bit 19 of the link's setup).
// And, from the look at the built-in screen (SurfaceLook.cpp, build 4b142ad): the firmware runs that panel with two pixels a tick, its
// timing generator counting half the widths at a measured 59.9 frames a second, which makes its pixel clock 106.7 MHz, half the
// picture's; the divider it has set for that (2938 / 18581) gives that clock from 675 MHz, where Linux's number for the PHY's output
// at that link rate is 1350 MHz.
// Both fit one explanation: at this link rate the PHY's output for the pixel clock is half of Linux's number. Then the picture went
// out at half its pace under clock words that said the full one, the controller ran out of pixels in every line, and the display
// got something new each frame. That is measured now instead of believed: the controller's status word at 0x24 says when a frame
// has ended (bit 6), so frames a second can be counted, and with one pixel a tick they are the pixel clock over the picture's size
// (should that word show nothing, the display's own count of frames tells the same from the other end).
// If the count is a half, two thirds or twice the picture's rate, the PHY's output is taken to be that much of Linux's number from
// then on (for this link rate, until the next start) and the way is set up again.
//
// Then up to five ways are set up one after the other, about five seconds each, and of each the log says how fast the controller
// ends frames and whether the display's sums stand still over four looks (a picture that does not change gives the same sums):
//   1  the small picture (the largest the display names up to 300 MHz), one pixel a tick: the measuring one, and what the OPPO Pad
//      Mini port has shown this controller family to do (up to 297 MHz);
//   2  the preferred picture, two pixels a tick at half the clock, the generator counting half the widths: what Linux and the
//      firmware run with the display processor's picture; whether the controller's own generator follows it is not known;
//   3  the small picture that way;
//   4  the preferred picture, one pixel a tick (what ran so far, now at its true clock: above 500 MHz for this display);
//   5  the preferred picture, two pixels a tick, the generator counting whole widths (the second setting of build c1fcf88).
// The one that stays is the first of 2, 1, 3, 4, 5 whose sums stood still; if none did, way 1. kern.surface_dp_try=N: way N alone
// after the measuring one.
uint64_t microseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}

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
    IOLog("Surface DP: port %u: %s %x: the display's sums red %02x%02x green %02x%02x blue %02x%02x, its count %x, its status %s%s; controller %x, its status word %x\n", n, what, value, sum[1],
          sum[0], sum[3], sum[2], sum[5], sum[4], count, text, read ? "" : " (NOT read)", g->controller[n].read(kReady, &p.faults), g->controller[n].read(0x24, &p.faults));
    return read && surface_dp_equalized(status, p.width);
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

// How fast the controller ends frames. Its status word at 0x24 holds four latched states, each with the bit that clears it one
// higher and its interrupt enable two higher (Linux dp_reg.h and dp_ctrl.c: ready for video 0, idle pattern sent 3, frame end 6,
// sums updated 9). Only the clearing bits are written; every enable stays at nothing, no interrupt is switched on. Looked at every
// millisecond: a look that came more than half a frame late could miss an end, so the longest gap is given with the count. The rate
// is taken from the first end seen to the last, in thousandths of a hertz.
struct Pace { uint32_t frames, mhz, gap, before, after, display; };
Pace pace(unsigned n, unsigned milliseconds)
{
    Port &p = g->port[n];
    const Window &d = g->controller[n];
    Pace out = {};
    out.before = d.read(0x24, &p.faults);
    d.write(0x24, (out.before & 0x249u) << 1, &p.faults);
    const uint64_t began = microseconds();
    uint64_t last = began, first_end = 0, last_end = 0;
    for (uint64_t now = began; now - began < milliseconds * 1000ull; now = microseconds()) {
        if (now - last > out.gap) out.gap = static_cast<uint32_t>(now - last);
        last = now;
        if (d.read(0x24, &p.faults) & 0x40) {
            d.write(0x24, 0x80, &p.faults);
            if (!out.frames++) first_end = now;
            last_end = now;
        }
        IOSleep(1);
    }
    out.after = d.read(0x24, &p.faults);
    if (out.frames > 1 && last_end > first_end) out.mhz = static_cast<uint32_t>((out.frames - 1) * 1000000000ull / (last_end - first_end));
    return out;
}

// The same from the display's side, should the controller's word show nothing: the display's count of the frames it has summed (four
// bits at 0x246) looked at every 100 ms for 1.2 s. Fewer than sixteen frames pass between two looks up to 150 frames a second, and
// one frame more or less is under a thirtieth of what thirty frames a second come to. Thousandths of a hertz; 0 when it could
// not be read.
uint32_t counted(unsigned n)
{
    Port &p = g->port[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    const uint8_t on = 1;
    uint8_t before = 0, now = 0;
    uint32_t frames = 0;
    if (!put(io, p, 0x270, &on, 1)) return 0;
    IOSleep(50);
    if (!get(io, p, 0x246, &before, 1)) return 0;
    // The owner's display does not sum frames for the first seconds after a link's first training (build ae88bae: its count stood
    // still for the three seconds the first way was looked at, and ran in every way after it). So the count is waited for, six
    // seconds at most, and frames are counted from when it first moves.
    for (unsigned waited = 0; waited < 6000; waited += 100) {
        IOSleep(100);
        if (!get(io, p, 0x246, &now, 1)) return 0;
        if ((now ^ before) & 15) break;
    }
    if (!((now ^ before) & 15)) return 0;
    before = now;
    const uint64_t began = microseconds();
    uint64_t last = began;
    for (unsigned k = 0; k < 12; ++k) {
        IOSleep(100);
        if (!get(io, p, 0x246, &now, 1)) return 0;
        last = microseconds();
        frames += static_cast<uint32_t>(now - before) & 15;
        before = now;
    }
    return last > began ? static_cast<uint32_t>(frames * 1000000000ull / (last - began)) : 0;
}

// Does a whole picture arrive? The display's sums of a frame at four looks: a picture that stands still gives the same sums each
// time. This display's count of summed frames does not go on then (build 82584c4: it stood at 22 for a minute under a picture the
// owner photographed) and runs only while what arrives changes; and for some seconds after a link's first training it sums
// nothing, which reads as the same nothing four times. So: the same sums, and not nothing.
bool steady(unsigned n, unsigned way)
{
    Port &p = g->port[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    const uint8_t on = 1;
    uint8_t sum[4][6] = {}, count[4] = {};
    char text[4][2 * 6 + 1] = {};
    static const uint8_t kNothing[6] = {};
    bool read = put(io, p, 0x270, &on, 1), same = true, counts = false;
    IOSleep(100);
    for (unsigned k = 0; k < 4; ++k) {
        IOSleep(150);
        read = get(io, p, 0x246, &count[k], 1) && get(io, p, 0x240, sum[k], 6) && read;
        hex(text[k], sum[k], 6);
        same = same && !memcmp(sum[k], sum[0], 6);
        counts = counts || ((count[k] ^ count[0]) & 15);
    }
    const bool still = read && same && memcmp(sum[0], kNothing, 6);
    IOLog("Surface DP: port %u: way %u: the display's sums of four frames: %s %s %s %s, its counts %x %x %x %x%s: %s\n", n, way, text[0], text[1], text[2], text[3], count[0], count[1], count[2],
          count[3], counts ? " (running)" : "", !read ? "NOT read" : still ? "they stand still: a whole picture arrives" : same ? "it has summed nothing yet" :
          "they change from frame to frame: what arrives is not the picture");
    return still;
}

// ---- stage 4, first part: the picture from the display processor (2027-01-01) ---------------------------------------------------------
// Stage 3's picture is the controller's own. What macOS would show has to come the way the built-in screen's picture comes: from
// the display processor (mdss_mdp), through one of its timing interfaces into the DisplayPort controller. The built-in screen's path
// is the firmware's and stays as it is (control path 0, pipe 0, the interface of controller 3; SurfaceLook.cpp read it). A second
// path is set up beside it from blocks the firmware does not use: control path 2, mixer 2 with its ping-pong 2, and the interface
// of this port's controller. Only those three blocks are written, and only after they are found unused; the pipes, the other
// paths and mixers, the built-in screen's interface and the processor's top registers are not written.
// This part shows no memory yet: a mixer with no pipe gives its border colour, which is a whole picture of one colour, and that is
// enough to say whether the path works. A picture from memory needs the I/O memory unit's answer first (look4(), read only): the
// display block's stream is sent to a translating context the firmware made (the unit's entry for stream 1de0, boot 52's list),
// and what that context lets the processor read beside the firmware's own picture is what the next part has to know.
// The order and the registers are Linux's (dpu_encoder_phys_vid.c: drm_mode_to_intf_timing_params,
// dpu_encoder_phys_vid_setup_timing_engine; dpu_hw_intf.c: dpu_hw_intf_setup_timing_engine, dpu_hw_intf_bind_pingpong_blk;
// dpu_hw_ctl.c: dpu_hw_ctl_intf_cfg_v1, the flush words; dpu_hw_lm.c, the mixers of this generation; SurfaceDpuTables.h has the
// numbers) and the OPPO Pad Mini port's (Opd2515DpuProbe.cpp and Opd2515DpWide.h at ea27bde, BSD-2-Clause-Patent: the same steps on
// that chip's control path 1). The interface's timing for DisplayPort, with the front porches counted into the back ones and the
// widths halved for two pixels a tick, gives for the built-in panel's picture exactly the words the firmware has in that panel's
// interface (hsync 49a0008, across 4990050, down d3fc..1b245b: SurfaceLook's lines of build 4b142ad), which is the check made on
// this machine.
namespace dpu = surfaceDpu;
constexpr unsigned kPath = 2, kLayer = 2;
// The second part's (a picture from memory, below): sspp_0 is the firmware's pipe, sspp_1 is taken, and sspp_2 for the right half of a
// picture on two mixers; mixer 3 is mixer 2's partner.
constexpr unsigned kTheirPipe = 0, kPipeOurs = 1, kPipeRight = 2, kLayerRight = 3;

// The picture's timing as the processor's interface counts it. wide: two pixels a clock tick.
struct Fed { uint32_t hsync, period, pulse, across, down_from, down_to, data, polarity, size; };
Fed fedTiming(const surface_dp_picture &m, bool wide)
{
    uint32_t width = m.width, sync = m.h_sync, front = m.h_front, back = m.h_blank - m.h_front - m.h_sync;
    uint32_t vfront = m.v_front, vback = m.v_blank - m.v_front - m.v_sync;
    if (wide) {
        back = (back + front) / 2;
        front = 0;
        vback += vfront;
        vfront = 0;
        width /= 2;
        sync /= 2;
    }
    const uint32_t line = sync + back + width + front, lines = m.v_sync + vback + m.height + vfront, start = back + sync;
    Fed f = {};
    f.hsync = line << 16 | sync;
    f.period = lines * line;
    f.pulse = m.v_sync * line;
    f.across = (start + width - 1) << 16 | start;
    f.down_from = (m.v_sync + vback) * line + start;
    f.down_to = (lines - vfront) * line - 1 - front;
    f.data = f.across;
    f.polarity = (m.v_positive ? 0u : 2u) | (m.h_positive ? 0u : 1u);
    f.size = static_cast<uint32_t>(m.height) << 16 | m.width;
    return f;
}

bool pipe(unsigned n, const surface_dp_picture &m, bool pair);

// The mixer's border colour, ten bits a component, and the word that makes the path take it at the next frame.
void colour(unsigned n, uint32_t first, uint32_t second, uint32_t third)
{
    Port &p = g->port[n];
    const Window &u = g->dpu;
    u.write(dpu::kMixer[kLayer] + dpu::kLmBorderColor0V12, (first & 0x3ff) | (second & 0x3ff) << 16, &p.faults);
    u.write(dpu::kMixer[kLayer] + dpu::kLmBorderColor1V12, third & 0x3ff, &p.faults);
    u.write(dpu::kCtl[kPath] + dpu::kCtlFlush, dpu::kCtlFlushMaskCtl | 1u << dpu::kMixerFlush[kLayer], &p.faults);
}

// The second path set up and its interface started. Called from light() with the link trained and the pixel clock running, before
// the controller is told to send. 0: not done, and nothing of the processor was written.
bool feed(unsigned n, const surface_dp_picture &m, bool wide)
{
    Port &p = g->port[n];
    const Window &u = g->dpu;
    const bool memory = p.memory.on, pair = memory && p.memory.pair;
    if (n != 1 || !u.at || m.width > (pair ? 2 * dpu::kMixerWidth : dpu::kMixerWidth) || m.interlaced || (pair && !wide)) {
        IOLog("Surface DP: port %u: the display processor is not used for this picture (%u wide, one mixer makes %u)\n", n, m.width, dpu::kMixerWidth);
        return false;
    }
    const unsigned mergeOf = dpu::kPingPongMerge[dpu::kMixerPingPong[kLayer]];
    const uint32_t ctl = dpu::kCtl[kPath], lm = dpu::kMixer[kLayer], in = dpu::kInterface1, mine = 1u << dpu::kInterface1Number,
                   layer = 1u << dpu::kMixerActive[kLayer] | (pair ? 1u << dpu::kMixerActive[kLayerRight] : 0), taken = memory ? 1u << dpu::kPipeActive[kPipeOurs] | (pair ? 1u << dpu::kPipeActive[kPipeRight] : 0) : 0,
                   merged = pair ? 1u << mergeOf : 0;
    uint32_t faults = 0, elsewhere = 0;
    const uint32_t found[6] = {u.read(ctl + dpu::kCtlIntfActive, &faults), u.read(ctl + dpu::kCtlLayerActive, &faults), u.read(ctl + dpu::kCtlPipeActive, &faults),
                               u.read(ctl + dpu::kCtlFetchPipeActive, &faults), u.read(in + dpu::kIntfTimingEngineEn, &faults), u.read(in + dpu::kIntfMux, &faults)};
    for (unsigned k = 0; k < sizeof(dpu::kCtl) / sizeof(dpu::kCtl[0]); ++k) {
        if (k == kPath) continue;
        if ((u.read(dpu::kCtl[k] + dpu::kCtlIntfActive, &faults) & mine) || (u.read(dpu::kCtl[k] + dpu::kCtlLayerActive, &faults) & layer) ||
            ((u.read(dpu::kCtl[k] + dpu::kCtlPipeActive, &faults) | u.read(dpu::kCtl[k] + dpu::kCtlFetchPipeActive, &faults)) & taken) ||
            (u.read(dpu::kCtl[k] + dpu::kCtlMerge3DActive, &faults) & merged))
            elsewhere |= 1u << k;
    }
    IOLog("Surface DP: port %u: the display processor's second path as found: path %u interfaces %x mixers %x pipes %x/%x; interface %u on=%x mux=%x; used by other paths %x (%u not read)\n",
          n, kPath, found[0], found[1], found[2], found[3], dpu::kInterface1Number, found[4], found[5], elsewhere, faults);
    if (faults || found[0] || found[1] || found[2] || found[3] || (found[4] & 1) || elsewhere || u.read(ctl + dpu::kCtlMerge3DActive, &faults)) {
        IOLog("Surface DP: port %u: the second path is not free: the display processor is left alone\n", n);
        return false;
    }
    // A picture from memory: its pipe and mixers first, as the firmware's own are set; nothing of the path is on yet.
    if (memory && !pipe(n, m, pair)) return false;
    SURFACE_DP_STEP(n, 5, "the display processor's second path: interface, control path, mixer");
    const Fed f = fedTiming(m, wide);
    // The interface's timing, in Linux's order.
    const uint32_t config = u.read(in + dpu::kIntfConfig, &p.faults) | dpu::kIntfCfgActiveHEn | dpu::kIntfCfgActiveVEn;
    u.write(in + dpu::kIntfHsyncCtl, f.hsync, &p.faults);
    u.write(in + dpu::kIntfVsyncPeriodF0, f.period, &p.faults);
    u.write(in + dpu::kIntfVsyncPulseWidthF0, f.pulse, &p.faults);
    u.write(in + dpu::kIntfDisplayHctl, f.across, &p.faults);
    u.write(in + dpu::kIntfDisplayVStartF0, f.down_from, &p.faults);
    u.write(in + dpu::kIntfDisplayVEndF0, f.down_to, &p.faults);
    u.write(in + dpu::kIntfActiveHctl, f.across, &p.faults);
    u.write(in + dpu::kIntfActiveVStartF0, f.down_from, &p.faults);
    u.write(in + dpu::kIntfActiveVEndF0, f.down_from + m.height * (f.hsync >> 16) - 1, &p.faults);
    u.write(in + dpu::kIntfBorderColor, 0, &p.faults);
    u.write(in + dpu::kIntfUnderflowColor, 0xff, &p.faults);
    u.write(in + dpu::kIntfHsyncSkew, 0, &p.faults);
    u.write(in + dpu::kIntfPolarityCtl, f.polarity, &p.faults);
    u.write(in + dpu::kIntfFrameLineCountEn, 3, &p.faults);
    u.write(in + dpu::kIntfConfig, config, &p.faults);
    u.write(in + dpu::kIntfPanelFormat, 0x213f, &p.faults);                 // 8 bits a colour, red green blue
    u.write(in + dpu::kIntfConfig2, dpu::kIntfCfg2DataHctlEn | (wide ? dpu::kIntfCfg2DatabusWiden : 0), &p.faults);
    u.write(in + dpu::kIntfDisplayDataHctl, f.data, &p.faults);
    u.write(in + dpu::kIntfActiveDataHctl, 0, &p.faults);
    // The control path: this interface, this mixer, no pipe. Then which ping-pong feeds the interface.
    u.write(ctl + dpu::kCtlTop, dpu::kCtlDefaultGroupId << 28, &p.faults);
    u.write(ctl + dpu::kCtlIntfActive, mine, &p.faults);
    if (!memory) u.write(ctl + dpu::kCtlMerge3DActive, 0, &p.faults);
    u.write(in + dpu::kIntfMux, (found[5] & ~0xfu) | dpu::kMixerPingPong[kLayer], &p.faults);
    if (memory) {
        // The pipe and the mixers are set (pipe()): the control path is told of them, and two mixers are joined by their merge block.
        u.write(ctl + dpu::kCtlMerge3DActive, merged, &p.faults);
        if (pair) {
            u.write(dpu::kMerge[mergeOf] + dpu::kMerge3DMode, dpu::kMergeSideBySide, &p.faults);
            u.write(ctl + dpu::kCtlMerge3DFlush, merged, &p.faults);
        }
        u.write(ctl + dpu::kCtlLayerActive, layer, &p.faults);
        u.write(ctl + dpu::kCtlPipeActive, taken, &p.faults);
        u.write(ctl + dpu::kCtlFetchPipeActive, taken, &p.faults);
    } else {
        // The mixer: the picture's size, nothing staged, and its border colour as the picture.
        u.write(lm + dpu::kLmOutSize, f.size, &p.faults);
        u.write(lm + dpu::kLmOpMode, u.read(lm + dpu::kLmOpMode, &p.faults) & ~(1u << 31), &p.faults);
        u.write(lm + dpu::kLmBgSrcSelV12, dpu::kLmBgSrcSelV12ResetValue, &p.faults);
        for (const uint32_t stage : dpu::kMixerStage) u.write(lm + stage + dpu::kLmBlend0FgSrcSelV12, dpu::kLmBgSrcSelV12ResetValue, &p.faults);
        u.write(lm + dpu::kLmBorderColor0V12, 0x3ff, &p.faults);
        u.write(lm + dpu::kLmBorderColor1V12, 0, &p.faults);
        u.write(ctl + dpu::kCtlLayerActive, layer, &p.faults);
        u.write(ctl + dpu::kCtlPipeActive, 0, &p.faults);
    }
    // All of it taken at once, and the interface started.
    u.write(ctl + dpu::kCtlIntfFlush, mine, &p.faults);
    u.write(ctl + dpu::kCtlFlush, 1u << dpu::kIntfIdx | dpu::kCtlFlushMaskCtl | 1u << dpu::kMixerFlush[kLayer] | (pair ? 1u << dpu::kMixerFlush[kLayerRight] | 1u << dpu::kMerge3DIdx : 0) |
                                  (memory ? 1u << dpu::kPipeFlush[kPipeOurs] | (pair ? 1u << dpu::kPipeFlush[kPipeRight] : 0) : 0), &p.faults);
    u.write(in + dpu::kIntfTimingEngineEn, 1, &p.faults);
    p.piped = memory;
    p.paired = pair;
    p.fed = true;
    IOSleep(40);
    // Two lines: the log keeps 255 characters of a message (build 8f9c9e2 lost the end of this one).
    IOLog("Surface DP: port %u: the display processor feeds the controller: interface %u hsync %x period %x across %x down %x..%x config %x/%x mux %x on %x status %x\n", n, dpu::kInterface1Number,
          f.hsync, f.period, f.across, f.down_from, f.down_to, u.read(in + dpu::kIntfConfig, &p.faults), u.read(in + dpu::kIntfConfig2, &p.faults), u.read(in + dpu::kIntfMux, &p.faults),
          u.read(in + dpu::kIntfTimingEngineEn, &p.faults), u.read(in + dpu::kIntfStatus, &p.faults));
    IOLog("Surface DP: port %u: its path %u: top %x interfaces %x mixers %x pipes %x merge %x, left to take %x; mixer %u size %x (%u accesses failed)\n", n, kPath, u.read(ctl + dpu::kCtlTop, &p.faults),
          u.read(ctl + dpu::kCtlIntfActive, &p.faults), u.read(ctl + dpu::kCtlLayerActive, &p.faults), u.read(ctl + dpu::kCtlFetchPipeActive, &p.faults), u.read(ctl + dpu::kCtlMerge3DActive, &p.faults),
          u.read(ctl + dpu::kCtlFlush, &p.faults), kLayer, u.read(lm + dpu::kLmOutSize, &p.faults), p.faults);
    return !p.faults;
}

// The second path taken away again, while the pixel clock still runs: the interface stopped, then the path's words back to nothing.
void starve(unsigned n)
{
    Port &p = g->port[n];
    const Window &u = g->dpu;
    const uint32_t ctl = dpu::kCtl[kPath], in = dpu::kInterface1;
    if (!p.fed || !u.at) return;
    u.write(in + dpu::kIntfTimingEngineEn, 0, &p.faults);
    IOSleep(40);
    u.write(in + dpu::kIntfMux, u.read(in + dpu::kIntfMux, &p.faults) | 0xf, &p.faults);
    u.write(ctl + dpu::kCtlIntfActive, 0, &p.faults);
    u.write(ctl + dpu::kCtlLayerActive, 0, &p.faults);
    if (p.piped) {
        u.write(ctl + dpu::kCtlPipeActive, 0, &p.faults);
        u.write(ctl + dpu::kCtlFetchPipeActive, 0, &p.faults);
    }
    if (p.paired) {
        const unsigned mergeOf = dpu::kPingPongMerge[dpu::kMixerPingPong[kLayer]];
        u.write(ctl + dpu::kCtlMerge3DActive, 0, &p.faults);
        u.write(dpu::kMerge[mergeOf] + dpu::kMerge3DMode, 0, &p.faults);
        u.write(ctl + dpu::kCtlMerge3DFlush, 1u << mergeOf, &p.faults);
    }
    u.write(ctl + dpu::kCtlIntfFlush, 1u << dpu::kInterface1Number, &p.faults);
    u.write(ctl + dpu::kCtlFlush, 1u << dpu::kIntfIdx | dpu::kCtlFlushMaskCtl | 1u << dpu::kMixerFlush[kLayer] | (p.paired ? 1u << dpu::kMixerFlush[kLayerRight] | 1u << dpu::kMerge3DIdx : 0) |
                                  (p.piped ? 1u << dpu::kPipeFlush[kPipeOurs] | (p.paired ? 1u << dpu::kPipeFlush[kPipeRight] : 0) : 0), &p.faults);
    p.piped = p.paired = false;
    p.fed = false;
    IOLog("Surface DP: port %u: the display processor's second path is taken away (interface on %x, path interfaces %x mixers %x)\n", n, u.read(in + dpu::kIntfTimingEngineEn, &p.faults),
          u.read(ctl + dpu::kCtlIntfActive, &p.faults), u.read(ctl + dpu::kCtlLayerActive, &p.faults));
}

// How fast the interface ends frames: its own count, half a second apart. Thousandths of a hertz.
uint32_t fedPace(unsigned n)
{
    Port &p = g->port[n];
    const Window &u = g->dpu;
    const uint64_t began = microseconds();
    const uint32_t before = u.read(dpu::kInterface1 + dpu::kIntfFrameCount, &p.faults);
    IOSleep(500);
    const uint32_t after = u.read(dpu::kInterface1 + dpu::kIntfFrameCount, &p.faults);
    const uint64_t took = microseconds() - began;
    return took ? static_cast<uint32_t>(static_cast<uint64_t>(after - before) * 1000000000ull / took) : 0;
}

// Read only, once a start: the display processor's control paths as the firmware left them, and the second path's other blocks.
// (What the I/O memory unit does with the display block's stream is reach()'s, below: build 8f9c9e2 read it for the first time.)
void look4()
{
    const Window &u = g->dpu;
    if (g->looked4 || !u.at) return;
    g->looked4 = true;
    uint32_t faults = 0;
    for (unsigned k = 0; k < sizeof(dpu::kCtl) / sizeof(dpu::kCtl[0]); ++k) {
        const uint32_t c = dpu::kCtl[k];
        IOLog("Surface DP: the display processor's path %u: top %x interfaces %x mixers %x pipes %x/%x merge %x\n", k, u.read(c + dpu::kCtlTop, &faults), u.read(c + dpu::kCtlIntfActive, &faults),
              u.read(c + dpu::kCtlLayerActive, &faults), u.read(c + dpu::kCtlPipeActive, &faults), u.read(c + dpu::kCtlFetchPipeActive, &faults), u.read(c + dpu::kCtlMerge3DActive, &faults));
    }
    {
        // The display processor's own clock, which every pipe and mixer works at: its source's two words and ten of its PLL. Linux
        // divides it by three from that PLL at every rate it has, so the PLL's setting is the clock's; a pipe needs it faster than the
        // pixels it reads in a second (Linux dpu_plane.c, _dpu_plane_calc_clk). It is the firmware's and is not set here.
        const Window &c = g->dispcc;
        char text[10 * 9 + 1];
        words(text, c, dpu::kCorePll, 10, &faults);
        IOLog("Surface DP: the display processor's clock: source %x %x; its PLL: %s (%u not read)\n", c.read(dpu::kCoreClock, &faults), c.read(dpu::kCoreClock + 4, &faults), text, faults);
    }
    {
        // The second path's other blocks as they stand: its mixer, the ping-pong after it and that one's merge block. The merge block
        // is not written by this driver (Linux writes it to nothing for one mixer): it is only said here what it holds.
        const uint32_t lm = dpu::kMixer[kLayer], pp = dpu::kPingPong[dpu::kMixerPingPong[kLayer]], merge = dpu::kMerge[dpu::kPingPongMerge[dpu::kMixerPingPong[kLayer]]];
        IOLog("Surface DP: the display processor's mixer %u: mode %x size %x source %x colour %x %x; ping-pong %u: %x %x %x %x; its merge block: %x %x %x (%u not read)\n", kLayer,
              u.read(lm + dpu::kLmOpMode, &faults), u.read(lm + dpu::kLmOutSize, &faults), u.read(lm + dpu::kLmBgSrcSelV12, &faults), u.read(lm + dpu::kLmBorderColor0V12, &faults),
              u.read(lm + dpu::kLmBorderColor1V12, &faults), dpu::kMixerPingPong[kLayer], u.read(pp + 0x0, &faults), u.read(pp + 0x4, &faults), u.read(pp + 0x8, &faults), u.read(pp + 0xc, &faults),
              u.read(merge + 0x0, &faults), u.read(merge + 0x4, &faults), u.read(merge + 0x8, &faults), faults);
    }
}

// ---- stage 4, second part: a picture from memory (2027-01-01) -------------------------------------------------------------------------
// Build 8f9c9e2 on the device: the second path works. The owner saw the mixer's three components (green, blue, red) and white, grey,
// white in both ways, the interface ended 59.96 and 59.88 frames a second, and the built-in screen was not disturbed. The same boot's
// look at the I/O memory unit: the display block's stream (1de0) is sent to context 3, a first-stage context that is switched off
// (control e0, no table), followed by a second stage in context 107 (kind 36b03). So the display processor's addresses are not
// translated by a table of the firmware's at the first stage, and a pipe's address register has 32 bits: what it reads must lie
// below 4 GiB, and this machine's kernel memory lies above (porting.toml, memory). The audio driver met the same and took memory
// below 4 GiB that is not the kernel's (SurfaceAudio.cpp, round 76); writing a context of this unit restarted the machine there
// (round 75), so the unit is not written here either.
// The picture's memory is the region the SoC's map keeps for the compute processor's firmware (glymur.dtsi cdsp_mem, 64 MiB at
// 8d900000), which nothing on this port loads. Before a pipe is pointed at it: every megabyte of it is written and read back with
// the fault caught, and the unit is asked, read only, whether the stream reaches it: the entry for the stream, the first-stage
// context (off, or the stream is left alone), and the second stage's table walked for the address the firmware's own picture is
// read from (which must come out as itself: the check on the walk) and for the whole of the new picture.
// The pipe is one the firmware does not use (sspp_1, a VIG pipe as the firmware's sspp_0 is). What a pipe and a mixer have to be
// told for this panel's kind of picture is taken from the firmware's own: every setting Linux's driver writes for a picture
// (dpu_hw_sspp.c, SurfaceDpuTables.h kPipeSettings) is copied from the firmware's pipe, with the size, the line's length and the
// address the new picture's; the mixer's stages are copied from the firmware's mixer with the pipe's name changed. So the picture
// is in the format the built-in screen's is in.
// Pictures tried: the small one on one mixer with one pixel a tick; then the preferred one (3840 x 2160 on the owner's display) on
// two mixers side by side, joined by their merge block, with two pixels a tick, which is how Linux makes a picture wider than one
// mixer, each half read by a pipe of its own (sspp_1 and sspp_2; Linux takes two when the processor's clock is too slow for one
// pipe to read the whole width, and that clock is the firmware's here: it is read and logged, not set). When the small one does not
// come whole, the least picture the display names is tried, which asks least of that clock. Each shows colour bars with a white
// line along all four edges, a grey ramp below and one, two or three squares (one: the small picture; two: the preferred; three:
// the least), and after six seconds the bars in the opposite order, drawn by writing the memory alone.
// Whether the picture on the display is the one in the memory does not rest on the owner's eyes: a display sums each frame (the
// sums stage 3 used), and what it sums is known. In build 8f9c9e2 the owner's display gave 59b7 for a frame of 2560 x 1440 all ff
// and 2315 for one all 40; of 480 ways to sum tried on a host exactly one gives both: CRC-16 with the polynomial 8005, begun at 0,
// highest bit first, over every pixel of the frame in order, each colour's 8 bits followed by 8 zero bits. draw() works the three
// sums of its own picture out as it writes it, and a look compares. Equal: every pixel arrived as written.
constexpr uint32_t kFaultBits = 0xc00001feu;                            // a context's fault status: its faults, several at once, stalled

// An entry of a table of the unit, read from memory. A table's page stays mapped while the walk is at its level.
struct Tables {
    IOMemoryMap *map[4] = {};
    uint64_t page[4] = {};
    bool entry(unsigned level, uint64_t physical, uint64_t *value)
    {
        const uint64_t want = physical & ~0xfffull;
        if (!map[level] || page[level] != want) {
            if (map[level]) map[level]->release();
            IODeviceMemory *memory = IODeviceMemory::withRange(want, 0x1000);
            map[level] = memory ? memory->map(kIOMapAnywhere | kIOMapReadOnly) : nullptr;
            if (memory) memory->release();
            page[level] = want;
            if (!map[level]) return false;
        }
        volatile uint32_t *at = reinterpret_cast<volatile uint32_t *>(map[level]->getVirtualAddress() + (physical & 0xff8));
        uint32_t low = 0, high = 0;
        uint64_t esr = 0;
        if (!yoga_safe_mmio_rd32(at, &low, &esr) || !yoga_safe_mmio_rd32(at + 1, &high, &esr)) return false;
        *value = static_cast<uint64_t>(high) << 32 | low;
        return true;
    }
    void close()
    {
        for (IOMemoryMap *&m : map) {
            if (m) m->release();
            m = nullptr;
        }
    }
};

// A second-stage table of 4 KiB pages: where it begins, how many address bits it takes, its first level.
struct Stage2 { uint64_t table; unsigned bits, first; };
// 1: the address may be read and *out is where that is; 0: it is not mapped for reading; -1: a table could not be read.
int walk(Tables &t, const Stage2 &s, uint64_t address, uint64_t *out, unsigned *level, uint64_t *word)
{
    if (address >> s.bits) return 0;
    uint64_t at = s.table;
    for (unsigned l = s.first; l <= 3; ++l) {
        const unsigned shift = 39 - 9 * l;
        const uint64_t index = (address >> shift) & (l == s.first ? (1ull << (s.bits - shift)) - 1 : 0x1ff);
        if (!t.entry(l, at + 8 * index, word)) return -1;
        *level = l;
        if (!(*word & 1)) return 0;
        if (l < 3 && (*word & 2)) {
            at = *word & 0x0000fffffffff000ull;
            continue;
        }
        if (l == 0 || (l == 3 && !(*word & 2))) return 0;
        const uint64_t within = (1ull << shift) - 1;
        *out = (*word & 0x0000fffffffff000ull & ~within) | (address & within);
        return (*word >> 6 & 1) ? 1 : 0;                                // the second stage's permission to read
    }
    return 0;
}

uint32_t unitHolds();

// May the display block read the `bytes` at `from`, as the unit stands? Asked once; the unit is read and not written.
bool reach(unsigned n, uint64_t from, uint64_t bytes)
{
    if (g->reach) return g->reach > 0;
    g->reach = -1;
    uint32_t faults = 0;
    Window unit;
    if (!unit.open(dpu::kUnit, 0x10000)) return false;
    const uint32_t control = unit.read(0, &faults), id0 = unit.read(0x20, &faults), id1 = unit.read(0x24, &faults), entries = id0 & 0xff, whole = unit.read(0x48, &faults);
    const uint32_t page = id1 >> 31 ? 0x10000 : 0x1000, pages = 2u << (id1 >> 28 & 7), banks = id1 & 0xff;
    int found = -1;
    uint32_t action = 0;
    for (uint32_t k = 0; k < entries && found < 0; ++k) {
        const uint32_t m = unit.read(0x800 + 4 * k, &faults);
        if (m == 0xffffffffu || !(m >> 31) || (((m & 0x7fff) ^ dpu::kStream) & ~(m >> 16 & 0x7fff) & 0x7fff)) continue;
        found = static_cast<int>(k);
        action = unit.read(0xc00 + 4 * k, &faults);
    }
    unit.map->release();
    const uint32_t kind = action >> 16 & 3, bank = action & 0xff;
    if (faults || found < 0 || kind == 2 || (kind == 0 && bank >= banks)) {
        IOLog("Surface DP: the I/O memory unit: control %x, the display's stream: entry %d action %x (%u not read): no picture from memory\n", control, found, action, faults);
        return false;
    }
    if (kind == 1) {
        IOLog("Surface DP: the I/O memory unit: the display's stream passes through as it is (entry %d, action %x)\n", found, action);
        g->reach = 1;
        g->faultsBefore = unitHolds();
        return true;
    }
    // Sent to a context: what kind it is, whether it translates, and the second stage behind it.
    SURFACE_DP_STEP(n, 7, "the I/O memory unit's contexts for the display's stream, read");
    uint32_t kinds[2] = {}, sixty = 0, on[2] = {}, setup = 0;
    uint64_t table = 0;
    Window second, context;
    if (!second.open(dpu::kUnit + page, 0x1000)) return false;
    kinds[0] = second.read(4 * bank, &faults);
    const uint32_t type = kinds[0] >> 16 & 3, behind = type == 3 ? kinds[0] >> 8 & 0xff : type == 0 ? bank : 0xffffffffu;
    if (behind != 0xffffffffu && behind < banks) {
        kinds[1] = second.read(4 * behind, &faults);
        sixty = second.read(0x800 + 4 * behind, &faults);
    }
    second.map->release();
    g->contextAt[0] = dpu::kUnit + static_cast<uint64_t>(pages + bank) * page;
    if (!context.open(g->contextAt[0], 0x1000)) return false;
    on[0] = context.read(0, &faults);
    context.map->release();
    context.at = nullptr;
    if (behind != 0xffffffffu && behind < banks && behind != bank) {
        g->contextAt[1] = dpu::kUnit + static_cast<uint64_t>(pages + behind) * page;
        if (!context.open(g->contextAt[1], 0x1000)) return false;
        on[1] = context.read(0, &faults);
        table = static_cast<uint64_t>(context.read(0x24, &faults)) << 32 | context.read(0x20, &faults);
        setup = context.read(0x30, &faults);
        context.map->release();
    }
    IOLog("Surface DP: the I/O memory unit: the display's stream: entry %d, context %u (kind %x, control %x); behind it context %d (kind %x, 64-bit %x, control %x, table %llx, "
          "setup %x); the unit's own faults %x (%u not read)\n", found, bank, kinds[0], on[0], behind == 0xffffffffu ? -1 : static_cast<int>(behind), kinds[1], sixty, on[1], table, setup,
          whole, faults);
    if (faults || type == 2 || (type != 0 && (on[0] & 1)) || (type == 3 && behind >= banks)) {
        IOLog("Surface DP: the I/O memory unit: the stream is translated at the first stage, or stopped, or was not read: no picture from memory\n");
        return false;
    }
    if (type == 1 || (type == 3 && !(on[1] & 1)) || (type == 0 && !(on[0] & 1))) {
        IOLog("Surface DP: the I/O memory unit: no stage translates the display's stream: it reads memory at the addresses it is given\n");
        g->reach = 1;
        g->faultsBefore = unitHolds();
        return true;
    }
    if (type == 0) return false;                                        // a second stage alone, and on: its registers were not read above
    // The second stage's table. 64-bit tables of 4 KiB pages: the address bits and the first level from its setup word.
    Stage2 s = {table & 0x0000fffffffff000ull, 64 - (setup & 0x3f), 2 - (setup >> 6 & 3)};
    const unsigned top = 39 - 9 * s.first;
    if (!(sixty & 1) || (setup >> 14 & 3) || (setup >> 6 & 3) > 2 || s.bits <= top || s.bits - top > 13 || s.bits > 48 || !s.table) {
        IOLog("Surface DP: the I/O memory unit: the second stage's tables are of a kind this does not walk: no picture from memory\n");
        return false;
    }
    SURFACE_DP_STEP(n, 8, "the second stage's table of the I/O memory unit, read from memory");
    Tables t;
    uint64_t out = 0, word = 0;
    unsigned level = 0, steps = 0;
    const uint64_t theirs = g->dpu.read(dpu::kPipe[kTheirPipe] + dpu::kSsppSrc0Addr, &faults);
    const int known = walk(t, s, theirs, &out, &level, &word);
    IOLog("Surface DP: the I/O memory unit: second stage, %u address bits from level %u: the firmware's picture at %llx: level %u entry %llx: %s %llx\n", s.bits, s.first, theirs, level, word,
          known < 0 ? "NOT read" : known ? "read at" : "NOT mapped", out);
    int all = known == 1 && out == theirs ? 1 : 0;
    uint64_t at = from, first = 0;
    unsigned firstLevel = 0;
    for (; all == 1 && at < from + bytes; ++steps) {
        all = walk(t, s, at, &out, &level, &word);
        if (all == 1 && out != at) all = 0;
        if (!steps) {
            first = word;
            firstLevel = level;
        }
        if (all == 1) at = (at | ((1ull << (39 - 9 * level)) - 1)) + 1;
    }
    t.close();
    IOLog("Surface DP: the I/O memory unit: second stage, the new picture's %llu bytes at %llx: %u pieces, the first at level %u entry %llx: %s%s\n", bytes, from, steps, firstLevel, first,
          all == 1 ? "all of it is read at its own address" : all ? "a table was NOT read" : "NOT all mapped one to one", all == 1 ? "" : ": no picture from memory");
    if (all == 1) {
        g->reach = 1;
        g->faultsBefore = unitHolds();
        IOLog("Surface DP: the I/O memory unit: faults held before any pipe of ours reads: %x\n", g->faultsBefore);
    }
    return all == 1;
}

// The faults the unit holds for the display's stream, its own and its two contexts', that it did not hold when reach() asked. 0: none.
uint32_t unitHolds()
{
    uint32_t faults = 0, all = 0;
    Window unit;
    if (unit.open(dpu::kUnit, 0x1000)) {
        all = unit.read(0x48, &faults);
        unit.map->release();
    }
    for (const uint64_t at : g->contextAt) {
        Window context;
        if (!at || !context.open(at, 0x1000)) continue;
        all |= context.read(0x58, &faults) & kFaultBits;
        context.map->release();
    }
    return faults ? 0xffffffffu : all;
}
uint32_t unitFaults() { const uint32_t now = unitHolds(); return now == 0xffffffffu ? now : now & ~g->faultsBefore; }

// The picture's memory, mapped once and for good: each megabyte's first word and the region's last, written and read back.
bool canvasOpen(unsigned n)
{
    if (g->canvas) return true;
    if (g->canvasAsked) return false;
    g->canvasAsked = true;
    SURFACE_DP_STEP(n, 9, "the picture's memory mapped, and 65 words of it written and read back");
    IODeviceMemory *memory = IODeviceMemory::withRange(dpu::kSpare, dpu::kSpareBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    if (memory) memory->release();
    volatile uint32_t *at = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
    unsigned bad = 0, tried = 0;
    const uint64_t megabytes = dpu::kSpareBytes >> 20;
    for (uint64_t k = 0; at && k <= megabytes; ++k) {                   // each megabyte's first word, and the last word of all
        const uint64_t word = k < megabytes ? k << 18 : dpu::kSpareBytes / 4 - 1;
        const uint32_t sent = 0x5a000000u ^ static_cast<uint32_t>(word);
        uint32_t back = 0;
        uint64_t esr = 0;
        ++tried;
        if (!yoga_safe_mmio_wr32(at + word, sent, &esr) || !yoga_safe_mmio_rd32(at + word, &back, &esr) || back != sent) ++bad;
    }
    IOLog("Surface DP: the picture's memory: %llu MiB at %llx (kept by the SoC's map for the compute processor's firmware, which is never loaded): %s, %u places tried, %u did NOT hold\n",
          static_cast<unsigned long long>(dpu::kSpareBytes >> 20), static_cast<unsigned long long>(dpu::kSpare), at ? "mapped" : "NOT mapped", tried, bad);
    if (!at || bad) {
        if (map) map->release();
        return false;
    }
    g->canvas = at;
    return true;
}

// One step of a display's sum of a frame: a colour's 8 bits and 8 zero bits, highest first, polynomial 8005.
uint16_t summed(uint16_t sum, uint8_t colour)
{
    static uint16_t table[256];
    static bool made;
    if (!made) {
        for (unsigned k = 0; k < 256; ++k) {
            uint16_t c = static_cast<uint16_t>(k << 8);
            for (unsigned b = 0; b < 8; ++b) c = static_cast<uint16_t>(c & 0x8000 ? (c << 1) ^ 0x8005 : c << 1);
            table[k] = c;
        }
        made = true;
    }
    sum = static_cast<uint16_t>((sum << 8) ^ table[(sum >> 8) ^ colour]);
    return static_cast<uint16_t>((sum << 8) ^ table[sum >> 8]);
}

// The test picture, written into the memory: colour bars (turn 1: in the opposite order), a white line along all four edges, a
// ramp from black to white in the lowest quarter, and `marks` grey squares with a white rim in the middle of the bars. The sums a
// display makes of it are worked out on the way (g->expect).
void draw(uint32_t width, uint32_t height, unsigned turn, unsigned marks)
{
    static const uint32_t kBars[8] = {0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x000000};
    volatile uint32_t *to = g->canvas;
    const uint32_t ramp = height * 3 / 4, side = height / 6, upper = ramp / 2 - side / 2;
    uint16_t sum[3] = {};
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t c;
            if (x < 2 || y < 2 || x >= width - 2 || y >= height - 2) c = 0xffffff;
            else if (y >= ramp) c = (x * 255 / (width - 1)) * 0x010101;
            else c = kBars[turn ? 7 - x * 8 / width : x * 8 / width];
            if (y >= upper && y < upper + side) {
                for (unsigned k = 0; k < marks; ++k) {
                    const uint32_t left = width * (2 * k + 1) / (2 * marks) - side / 2;
                    if (x < left || x >= left + side) continue;
                    c = x < left + 4 || y < upper + 4 || x >= left + side - 4 || y >= upper + side - 4 ? 0xffffff : 0x808080;
                }
            }
            to[static_cast<uint64_t>(y) * width + x] = 0xff000000u | c;
            sum[0] = summed(sum[0], static_cast<uint8_t>(c >> 16));
            sum[1] = summed(sum[1], static_cast<uint8_t>(c >> 8));
            sum[2] = summed(sum[2], static_cast<uint8_t>(c));
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned k = 0; k < 3; ++k) g->expect[k] = sum[k];
}

// Sixteen of a block's words from `first` on, those that are not nothing, as "place=word".
void nonzero(const char *whose, uint32_t block, const uint16_t *places, unsigned count, uint32_t *faults)
{
    char text[24 * 14 + 1];
    for (unsigned from = 0; from < count; from += 24) {
        unsigned used = 0;
        text[0] = 0;
        for (unsigned k = from; k < count && k < from + 24; ++k) {
            const uint32_t v = g->dpu.read(block + places[k], faults);
            if (v) used += static_cast<unsigned>(snprintf(text + used, sizeof(text) - used, " %x=%x", places[k], v));
        }
        if (used) IOLog("Surface DP: %s:%s\n", whose, text);
    }
}

// The firmware's path for the built-in screen, found by its interface: the one pipe and the one mixer this was written to copy.
// -1: it is not of that shape. Else its mixer.
int theirMixer(uint32_t *faults)
{
    const Window &u = g->dpu;
    for (unsigned k = 0; k < sizeof(dpu::kCtl) / sizeof(dpu::kCtl[0]); ++k) {
        const uint32_t c = dpu::kCtl[k];
        if (!(u.read(c + dpu::kCtlIntfActive, faults) & 1u << dpu::kInterface3Number)) continue;
        const uint32_t layers = u.read(c + dpu::kCtlLayerActive, faults), pipes = u.read(c + dpu::kCtlPipeActive, faults), fetched = u.read(c + dpu::kCtlFetchPipeActive, faults);
        if (pipes != 1u << dpu::kPipeActive[kTheirPipe] || fetched != pipes) return -1;
        for (unsigned m = 0; m < sizeof(dpu::kMixer) / sizeof(dpu::kMixer[0]); ++m)
            if (layers == 1u << dpu::kMixerActive[m]) return m == kLayer || m == kLayerRight ? -1 : static_cast<int>(m);
        return -1;
    }
    return -1;
}

// The pipe and the mixers for a picture from memory, set as the firmware's own are; for two mixers, a pipe for each half. Called
// from feed() with the second path found free, before anything of the path is switched on. 0: the firmware's path is not what this
// copies, and nothing was written.
bool pipe(unsigned n, const surface_dp_picture &m, bool pair)
{
    Port &p = g->port[n];
    const Window &u = g->dpu;
    const uint32_t from = dpu::kPipe[kTheirPipe], theirName = static_cast<uint32_t>(dpu::kPipeVig[kTheirPipe]) << 6 | dpu::kPipeNumber[kTheirPipe],
                   leftName = static_cast<uint32_t>(dpu::kPipeVig[kPipeOurs]) << 6 | dpu::kPipeNumber[kPipeOurs],
                   rightName = static_cast<uint32_t>(dpu::kPipeVig[kPipeRight]) << 6 | dpu::kPipeNumber[kPipeRight], across = pair ? m.width / 2 : m.width,
                   ours = static_cast<uint32_t>(m.height) << 16 | across;
    uint32_t faults = 0;
    const int mixer = theirMixer(&faults);
    const uint32_t size = u.read(from + dpu::kSsppSrcSize, &faults), shown = u.read(from + dpu::kSsppOutSize, &faults);
    // The firmware's mixer: its source word and its stages, seven words each, with the firmware's pipe named somewhere in them.
    // The name is changed to the left pipe's; for two pipes the right one's goes into the place beside it, which Linux fills so
    // (dpu_hw_lm.c _set_staged_sspp) and which has to say "none" (c0) in the firmware's word.
    enum { kStages = sizeof(dpu::kMixerStage) / sizeof(dpu::kMixerStage[0]) };
    uint32_t source = 0, stage[kStages][7] = {}, mode = 0;
    unsigned named = 0, alone = 0;
    const auto renamed = [&](uint32_t word) {
        for (unsigned b = 0; b < 32; b += 8) {
            if ((word >> b & 0xff) != theirName) continue;
            word = (word & ~(0xffu << b)) | leftName << b;
            ++named;
            if (!pair) continue;
            if (b < 24 && (word >> (b + 8) & 0xff) == 0xc0) word = (word & ~(0xffu << (b + 8))) | rightName << (b + 8);
            else ++alone;
        }
        return word;
    };
    if (mixer >= 0) {
        const uint32_t lm = dpu::kMixer[mixer];
        mode = u.read(lm + dpu::kLmOpMode, &faults);
        source = renamed(u.read(lm + dpu::kLmBgSrcSelV12, &faults));
        for (unsigned k = 0; k < kStages; ++k)
            for (unsigned w = 0; w < 7; ++w) stage[k][w] = u.read(lm + dpu::kMixerStage[k] + 4 * w, &faults);
        for (unsigned k = 0; k < kStages; ++k) stage[k][1] = renamed(stage[k][1]);
    }
    IOLog("Surface DP: port %u: the firmware's picture: pipe %u size %x shown %x, mixer %d mode %x source %x, first stage %x %x %x; its pipe is named %u times in the mixer (%u not read)\n", n,
          kTheirPipe, size, shown, mixer, mode, source, stage[0][0], stage[0][1], stage[0][2], named, faults);
    if (!g->copied) {
        g->copied = true;
        nonzero("the firmware's pipe", from, dpu::kPipeSettings, sizeof(dpu::kPipeSettings) / sizeof(dpu::kPipeSettings[0]), &faults);
        nonzero("the pipe taken, as found", dpu::kPipe[kPipeOurs], dpu::kPipeSettings, sizeof(dpu::kPipeSettings) / sizeof(dpu::kPipeSettings[0]), &faults);
        nonzero("the pipe for a right half, as found", dpu::kPipe[kPipeRight], dpu::kPipeSettings, sizeof(dpu::kPipeSettings) / sizeof(dpu::kPipeSettings[0]), &faults);
    }
    if (faults || mixer < 0 || !named || alone || !size || size != shown || !dpu::kPipeVig[kTheirPipe] || !dpu::kPipeVig[kPipeOurs] || !dpu::kPipeVig[kPipeRight]) {
        IOLog("Surface DP: port %u: the firmware's path is not one unscaled pipe on one mixer, named there%s: no picture from memory this way\n", n,
              alone ? ", or has no free place beside its pipe" : "");
        return false;
    }
    SURFACE_DP_STEP(n, 6, "a pipe of the display processor that reads the picture's memory, and its mixers");
    for (unsigned side = 0; side < (pair ? 2u : 1u); ++side) {
        const uint32_t to = dpu::kPipe[side ? kPipeRight : kPipeOurs], lm = dpu::kMixer[side ? kLayerRight : kLayer];
        // The pipe: everything as the firmware's has it, but the size, the place, the line's length and the address.
        for (const uint16_t place : dpu::kPipeSettings) {
            uint32_t v = u.read(from + place, &p.faults);
            if (place == dpu::kSsppSrcXy || place == dpu::kSsppOutXy) v = side ? across : 0;       // the right half begins half way across, in the memory and on the screen
            else if (place == dpu::kSsppSrcYstride0) v = p.memory.stride;
            else if (place == dpu::kSsppSrcSize || place == dpu::kSsppOutSize || v == size) v = ours;
            u.write(to + place, v, &p.faults);
        }
        u.write(to + dpu::kSsppSrc0Addr, p.memory.address, &p.faults);
        u.write(to + dpu::kVigScaler + dpu::kQseed3OpMode, u.read(from + dpu::kVigScaler + dpu::kQseed3OpMode, &p.faults), &p.faults);
        u.write(to + dpu::kVigColour + dpu::kSsppVigCsc10OpMode, u.read(from + dpu::kVigColour + dpu::kSsppVigCsc10OpMode, &p.faults), &p.faults);
        // The mixer: its half (or the whole) of the picture, the right one marked as the right one, the firmware's stages.
        u.write(lm + dpu::kLmOutSize, ours, &p.faults);
        u.write(lm + dpu::kLmOpMode, (mode & 0x3fffffffu) | (side ? 1u << 31 : 0), &p.faults);
        u.write(lm + dpu::kLmBgSrcSelV12, source, &p.faults);
        for (unsigned k = 0; k < kStages; ++k)
            for (unsigned w = 0; w < 7; ++w) u.write(lm + dpu::kMixerStage[k] + 4 * w, stage[k][w], &p.faults);
        u.write(lm + dpu::kLmBorderColor0V12, 0, &p.faults);
        u.write(lm + dpu::kLmBorderColor1V12, 0, &p.faults);
    }
    return !p.faults;
}

struct Way { const surface_dp_picture *picture; bool wide, halved; const char *name; };
enum { kNotSent = -1, kChanging, kStill };
// One way set up, measured and left on. q: how fast the controller ended frames.
int look(unsigned n, const struct surface_typec_plan &plan, const Way &w, unsigned number, Pace *q)
{
    Port &p = g->port[n];
    *q = {};
    IOLog("Surface DP: port %u: way %u: %s\n", n, number, w.name);
    p.lit = light(n, plan, *w.picture, w.wide, w.halved, false);
    if (!p.lit) return kNotSent;
    (void)received(n, 1000);
    *q = pace(n, 800);
    q->display = counted(n);
    IOLog("Surface DP: port %u: way %u: the controller ended %u frames in 800 ms: %u.%03u a second, the picture's rate is %u.%03u (longest gap between two looks %u us; its status word was %x, is %x); "
          "the display counts %u.%03u a second\n", n, number, q->frames, q->mhz / 1000, q->mhz % 1000, p.refresh / 1000, p.refresh % 1000, q->gap, q->before, q->after, q->display / 1000,
          q->display % 1000);
    return steady(n, number) ? kStill : kChanging;
}

// A look at a picture from memory while it stays: the display's sums against the picture's own, its status, the pipe's address as
// the processor has it, the interface's count, the faults the unit holds, and whether the interface has run out of pixels (a bit the
// processor keeps since its start: it says something only while it is 0).
struct Seen { bool holds, there, equal, turned; };
Seen memLook(unsigned n, unsigned turn)
{
    Port &p = g->port[n];
    const Window &u = g->dpu;
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    uint8_t count = 0, status[6] = {}, sum[6] = {};
    char text[2 * 6 + 1] = "";
    const bool read = get(io, p, 0x246, &count, 1) && get(io, p, 0x240, sum, 6) && get(io, p, 0x202, status, 6);
    hex(text, status, 6);
    const uint16_t red = static_cast<uint16_t>(sum[1] << 8 | sum[0]), green = static_cast<uint16_t>(sum[3] << 8 | sum[2]), blue = static_cast<uint16_t>(sum[5] << 8 | sum[4]);
    Seen seen = {read && surface_dp_equalized(status, p.width), read && (red || green || blue), false, false};
    seen.equal = seen.there && red == g->expect[0] && green == g->expect[1] && blue == g->expect[2];
    seen.turned = seen.there && !seen.equal && red == g->expect[2] && green == g->expect[1] && blue == g->expect[0];
    IOLog("Surface DP: port %u: memory picture, look %u: the display's sums %04x %04x %04x, the picture's %04x %04x %04x: %s; count %x status %s%s\n", n, turn + 1, red, green, blue,
          g->expect[0], g->expect[1], g->expect[2], !seen.there ? "none yet" : seen.equal ? "EQUAL" : seen.turned ? "equal with red and blue exchanged" : "NOT equal", count, text,
          read ? "" : " (NOT read)");
    IOLog("Surface DP: port %u: memory picture, look %u: pipe at %x of %x, errors %x; frame %u status %x; to take %x; unit faults %x; ran dry %u\n", n, turn + 1,
          u.read(dpu::kPipe[kPipeOurs] + dpu::kSsppSrcAddrSwStatus, &p.faults), u.read(dpu::kPipe[kPipeOurs] + dpu::kSsppSrc0Addr, &p.faults),
          u.read(dpu::kPipe[kPipeOurs] + dpu::kSsppUbwcErrorStatus, &p.faults), u.read(dpu::kInterface1 + dpu::kIntfFrameCount, &p.faults), u.read(dpu::kInterface1 + dpu::kIntfStatus, &p.faults),
          u.read(dpu::kCtl[kPath] + dpu::kCtlFlush, &p.faults), unitFaults(), u.read(dpu::kTopStatus, &p.faults) >> dpu::kInterface1Underrun & 1);
    return seen;
}

// One picture from memory, for twelve seconds: the bars, then the bars in the opposite order.
struct Try { const surface_dp_picture *picture; bool pair; unsigned marks; const char *name; bool ran, proven; };
void memTry(unsigned n, const struct surface_typec_plan &plan, Try &t)
{
    Port &p = g->port[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    const surface_dp_picture &m = *t.picture;
    const uint8_t on = 1;
    if (p.lanes) down(n, true);
    draw(m.width, m.height, 0, t.marks);
    p.memory.address = static_cast<uint32_t>(dpu::kSpare);
    p.memory.stride = static_cast<uint32_t>(m.width) * 4;
    p.memory.pair = t.pair;
    p.memory.on = true;
    IOLog("Surface DP: port %u: a picture from memory: %s, %s\n", n, t.name, t.pair ? "two pixels a clock tick" : "one pixel a clock tick");
    p.lit = light(n, plan, m, t.pair, t.pair, true);
    p.memory.on = false;
    if (!p.lit) return;
    (void)received(n, 1000);
    (void)put(io, p, 0x270, &on, 1);
    const uint32_t pace = fedPace(n);
    Seen seen[2] = {};
    for (unsigned turn = 0; turn < 2; ++turn) {
        if (turn) draw(m.width, m.height, 1, t.marks);
        IOSleep(6000);
        seen[turn] = memLook(n, turn);
    }
    const uint32_t fault = unitFaults();
    // The display's sums: any look that has them and not the picture's speaks against this picture; one that has the picture's, with
    // none against, proves it.
    bool holds = true, there = false, wrong = false;
    for (const Seen &look : seen) {
        holds = holds && look.holds;
        there = there || look.there;
        wrong = wrong || (look.there && !look.equal && !look.turned);
    }
    t.ran = holds && !p.faults && !fault && pace * 100ull >= p.refresh * 95ull && pace * 100ull <= p.refresh * 105ull && !wrong;
    t.proven = t.ran && there;
    IOLog("Surface DP: port %u: a picture from memory, %s: %u.%03u frames a second of %u.%03u; the link %s; unit faults %x; the display's sums %s: %s\n", n, t.name, pace / 1000, pace % 1000,
          p.refresh / 1000, p.refresh % 1000, holds ? "holds" : "does NOT hold", fault, !there ? "were not there" : wrong ? "are NOT the picture's" : "are the picture's",
          t.proven ? "runs, and every pixel arrives as written" : t.ran ? "runs" : "does NOT run");
}

// A picture from memory: the small picture on one mixer; when that runs, the preferred picture on two mixers; when the small one is
// not proven by the display's sums, the least picture the display names. The best that is proven stays (the preferred, the small,
// the least), else the first that ran. 0: none ran, or the memory or the unit do not allow it, and everything of it is down.
bool memShow(unsigned n, const struct surface_typec_plan &plan, const surface_dp_picture &small)
{
    Port &p = g->port[n];
    if (!g->dpu.at && !g->dpu.open(surfaceLook::kDpu, 0x93000)) {
        IOLog("Surface DP: port %u: the display processor could not be mapped\n", n);
        return false;
    }
    look4();
    const surface_dp_picture &large = p.picture[0];
    const surface_dp_picture *least = nullptr;
    for (unsigned k = 0; k < p.pictures; ++k) {
        const surface_dp_picture &m = p.picture[k];
        if (m.interlaced || m.width < 1024 || m.width > dpu::kMixerWidth || m.pixel_khz >= small.pixel_khz || (least && m.pixel_khz >= least->pixel_khz)) continue;
        least = &m;
    }
    const bool two = !large.interlaced && large.width > dpu::kMixerWidth && large.width <= 2 * dpu::kMixerWidth && !(large.width & 3) &&
                     static_cast<uint64_t>(large.width) * large.height * 4 <= dpu::kSpareBytes;
    const uint64_t needs = static_cast<uint64_t>(small.width) * small.height * 4, most = two ? static_cast<uint64_t>(large.width) * large.height * 4 : needs;
    if (small.width > dpu::kMixerWidth || needs > dpu::kSpareBytes || (dpu::kSpare + dpu::kSpareBytes) >> 32) return false;
    if (!reach(n, dpu::kSpare, most > needs ? most : needs) || !canvasOpen(n)) {
        IOLog("Surface DP: port %u: no picture from memory: the unit or the memory does not allow it\n", n);
        return false;
    }
    Try tries[3] = {{&small, false, 1, "the small picture on one mixer", false, false}, {&large, true, 2, "the preferred picture on two mixers", false, false},
                    {least, false, 3, "the least picture on one mixer", false, false}};
    memTry(n, plan, tries[0]);
    if (tries[0].ran && two) memTry(n, plan, tries[1]);
    if (!tries[0].proven && least) memTry(n, plan, tries[2]);
    static const unsigned kOrder[3] = {1, 0, 2};
    int stays = -1, last = tries[2].picture && !tries[0].proven ? 2 : tries[0].ran && two ? 1 : 0;
    for (const unsigned k : kOrder) if (stays < 0 && tries[k].proven) stays = static_cast<int>(k);
    for (unsigned k = 0; k < 3; ++k) if (stays < 0 && tries[k].ran && k != 1) stays = static_cast<int>(k);
    if (stays < 0) {
        down(n, true);
        IOLog("Surface DP: port %u: no picture from memory ran\n", n);
        return false;
    }
    Try &t = tries[stays];
    if (stays != last || !p.lit) {
        down(n, true);
        draw(t.picture->width, t.picture->height, 0, t.marks);
        p.memory.pair = t.pair;
        p.memory.stride = static_cast<uint32_t>(t.picture->width) * 4;
        p.memory.on = true;
        p.lit = light(n, plan, *t.picture, t.pair, t.pair, true);
        p.memory.on = false;
        if (!p.lit) {
            down(n, true);
            return false;
        }
        (void)received(n, 1000);
    } else {
        draw(t.picture->width, t.picture->height, 0, t.marks);
    }
    IOLog("Surface DP: port %u: the picture from memory stays: %s%s\n", n, t.name, t.proven ? ", proven by the display's sums" : "");
    (void)steady(n, 8 + static_cast<unsigned>(stays));
    registers(n, 0x200);
    return true;
}

// Stage 5. The display as a screen of macOS: the preferred picture from memory on two mixers (the small one on one mixer for a
// display whose preferred picture one mixer carries or two cannot), set up once. For four to six seconds it shows the bars, and the
// display's sums of them go into the log as in stage 4; then both buffers are black and macOS is told. 0: it did not come, and
// everything of it is down (stage 4 follows).
uint32_t screenBits()
{
    return 1u << dpu::kPipeFlush[kPipeOurs] | (g->screen.pair ? 1u << dpu::kPipeFlush[kPipeRight] : 0);
}

// What macOS does with its screen, for the log: the class's counts, and the display processor's own.
void screenLook()
{
    const Window &u = g->dpu;
    uint32_t c[24], faults = 0;
    surface_screen_stats(c);
    ++g->screen.looks;
    IOLog("Surface DP: screen, look %u: macOS's frames taken %u, refused %u (last reason %u), ended %u; buffers shown %u, not taken in time %u; frame clocks %u\n", g->screen.looks, c[5], c[6],
          c[7], c[9], c[8], c[12], c[10]);
    IOLog("Surface DP: screen, look %u: last copy %u us, longest %u; waits for the GPU %u; interface frame %u, to take %x, ran dry %u, unit faults %x, failed %u\n", g->screen.looks, c[13],
          c[14], c[15], u.read(dpu::kInterface1 + dpu::kIntfFrameCount, &faults), u.read(dpu::kCtl[kPath] + dpu::kCtlFlush, &faults),
          u.read(dpu::kTopStatus, &faults) >> dpu::kInterface1Underrun & 1, unitFaults(), g->screen.faults + faults);
    IOLog("Surface DP: screen, look %u: format %x, %u plane(s), %u bytes a line, tone %u, %u helper(s); the middle pixel %08x %08x is shown as %08x; slices by the frame's thread %u\n",
          g->screen.looks, c[16], c[23], c[22], c[21] & 15, c[21] >> 4, c[17], c[18], c[19], c[20]);
}

// What a count of frames a second (in thousandths) says of the PHY's output for the pixel clock at this link rate, when `set` were
// set up with the number in use: taken over into sourceKhz. -1 no plain part of it, 0 Linux's number is right, above 0 it is not.
int paceTells(unsigned n, uint32_t pace, uint32_t set)
{
    Port &p = g->port[n];
    static const struct { uint32_t above, below; } kParts[4] = {{1, 1}, {1, 2}, {2, 3}, {2, 1}};
    const uint32_t linux = surface_usb3_dp_pixel_source(p.rate);
    int part = -1;
    for (int i = 0; i < 4 && pace; ++i) {
        const uint64_t at = static_cast<uint64_t>(set) * kParts[i].above / kParts[i].below;
        if (pace * 100ull >= at * 93 && pace * 100ull <= at * 107) part = i;
    }
    if (part < 0) {
        IOLog("Surface DP: port %u: %s: the PHY's output for the pixel clock is left at Linux's number, %u kHz, for now\n", n,
              pace ? "the frames a second are no plain part of what was set" : "neither the controller nor the display counts frames", linux);
        return part;
    }
    p.sourceKhz = static_cast<uint32_t>(static_cast<uint64_t>(linux) * kParts[part].above / kParts[part].below);
    p.sourceRate = p.rate;
    IOLog("Surface DP: port %u: measured: at %u.%02u Gbit/s the PHY's output for the pixel clock is %u kHz, %u/%u of Linux's number (%u kHz)%s\n", n, p.rate / 100, p.rate % 100,
          p.sourceKhz, kParts[part].above, kParts[part].below, linux, part ? ": set up again with that" : "");
    return part;
}

bool screenUp(unsigned n, const struct surface_typec_plan &plan, const surface_dp_picture &small)
{
    Port &p = g->port[n];
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    if (!g->dpu.at && !g->dpu.open(surfaceLook::kDpu, 0x93000)) {
        IOLog("Surface DP: port %u: the display processor could not be mapped\n", n);
        return false;
    }
    look4();
    const surface_dp_picture &large = p.picture[0];
    const bool two = !large.interlaced && large.width > dpu::kMixerWidth && large.width <= 2 * dpu::kMixerWidth && !(large.width & 3) &&
                     static_cast<uint64_t>(large.width) * large.height * 4 <= dpu::kSpareBytes;
    const surface_dp_picture &m = two || (!large.interlaced && large.width <= dpu::kMixerWidth) ? large : small;
    const uint64_t bytes = static_cast<uint64_t>(m.width) * m.height * 4;
    const uint32_t buffers = 2 * bytes <= dpu::kSpareBytes ? 2 : 1;
    if (m.width > (two ? 2 : 1) * dpu::kMixerWidth || bytes > dpu::kSpareBytes || (dpu::kSpare + dpu::kSpareBytes) >> 32) return false;
    if (!reach(n, dpu::kSpare, bytes * buffers) || !canvasOpen(n)) {
        IOLog("Surface DP: port %u: no screen for macOS: the unit or the memory does not allow a picture from memory\n", n);
        return false;
    }
    if (p.lanes) down(n, true);
    // The bars prove a way that has not run yet: the display's sums say whether they arrive, which takes some seconds. On four lanes at
    // 5.4 Gbit/s that is done (builds 85d1f10 to 41acc4f, every plug): black from the start, and macOS gets the display at once.
    const bool proven = plan.lanes == 4 && surface_dp_rate_of(p.abilities.rate) == 540 && two;
    if (proven) bzero(const_cast<uint32_t *>(g->canvas), static_cast<size_t>(bytes * buffers));
    else draw(m.width, m.height, 0, 2);
    p.memory.address = static_cast<uint32_t>(dpu::kSpare);
    p.memory.stride = static_cast<uint32_t>(m.width) * 4;
    p.memory.pair = two;
    p.memory.on = true;
    IOLog("Surface DP: port %u: a screen for macOS: %u x %u on %s, %u buffer(s) of %llu bytes\n", n, m.width, m.height, two ? "two mixers" : "one mixer", buffers,
          static_cast<unsigned long long>(bytes));
    p.lit = light(n, plan, m, two, two, true);
    // A link rate at which the PHY's output for the pixel clock is not known yet: the interface's own frames a second tell it, and
    // the picture is set up once more with what they say.
    if (p.lit && !(p.sourceKhz && p.sourceRate == p.rate) && paceTells(n, fedPace(n), p.refresh) > 0) {
        down(n, true);
        p.lit = light(n, plan, m, two, two, true);
    }
    p.memory.on = false;
    if (!p.lit) {
        down(n, true);
        return false;
    }
    (void)received(n, 1000);
    const uint8_t on = 1, off = 0;
    (void)put(io, p, 0x270, &on, 1);
    const uint32_t pace = fedPace(n);
    // The owner's display gives no sums for the first seconds of a link's first picture: one look after three and a half
    // seconds, and one more two seconds on when it had none.
    Seen seen = {};
    if (proven) {                                           // black gives no sums worth a look: the link, the unit and the frames' rate are looked at
        uint8_t status[6] = {};
        seen.holds = get(io, p, 0x202, status, 6) && surface_dp_equalized(status, p.width);
    }
    for (unsigned look = 0; look < 2 && !seen.there && !proven; ++look) {
        IOSleep(look ? 2000 : 3000);
        seen = memLook(n, look);
        if (!seen.holds) break;
    }
    (void)put(io, p, 0x270, &off, 1);
    const uint32_t fault = unitFaults();
    const bool wrong = seen.there && !seen.equal && !seen.turned;
    const bool runs = seen.holds && !p.faults && !fault && pace * 100ull >= p.refresh * 95ull && pace * 100ull <= p.refresh * 105ull && !wrong;
    IOLog("Surface DP: port %u: the screen's picture: %u.%03u frames a second of %u.%03u; the link %s; unit faults %x; the display's sums %s: %s\n", n, pace / 1000, pace % 1000,
          p.refresh / 1000, p.refresh % 1000, seen.holds ? "holds" : "does NOT hold", fault, proven ? "are not waited for" : !seen.there ? "were not there" : wrong ? "are NOT the picture's" : "are the picture's",
          runs ? "runs" : "does NOT run");
    if (!runs) {
        down(n, true);
        return false;
    }
    if (!proven) bzero(const_cast<uint32_t *>(g->canvas), static_cast<size_t>(bytes * buffers));
    surface_dp_screen &is = g->screen.is;
    bzero(&is, sizeof(is));
    is.picture = m;
    is.picture.refresh_mhz = p.refresh ? p.refresh : m.refresh_mhz;
    memcpy(is.maker, p.identity.maker, 3);
    is.product = p.identity.product;
    memcpy(is.name, p.identity.name, sizeof(is.name) - 1);
    is.width_cm = p.identity.width_cm;
    is.height_cm = p.identity.height_cm;
    is.stride = static_cast<uint32_t>(m.width) * 4;
    is.buffers = buffers;
    // The identity blocks this has read (two at most). A display with more is given to macOS as one with these: the first block's
    // count of further blocks, and with it its sum, say what is there.
    is.edid_bytes = p.blockBytes <= sizeof(is.edid) ? p.blockBytes : 0;
    memcpy(is.edid, p.blocks, is.edid_bytes);
    const uint8_t further = is.edid_bytes ? static_cast<uint8_t>(is.edid_bytes / 128 - 1) : 0;
    if (is.edid_bytes && is.edid[126] != further) {
        uint8_t sum = 0;
        is.edid[126] = further;
        for (unsigned k = 0; k < 127; ++k) sum = static_cast<uint8_t>(sum + is.edid[k]);
        is.edid[127] = static_cast<uint8_t>(0u - sum);
    }
    IOLockLock(gScreenLock);
    g->screen.port = n;
    g->screen.pair = two;
    g->screen.bytes = static_cast<uint32_t>(bytes);
    g->screen.buffers = buffers;
    g->screen.faults = g->screen.told = g->screen.looks = g->screen.showing = 0;
    g->screen.picture = m;
    g->screen.plan = plan;
    g->screen.dark = false;
    __atomic_store_n(&gScreenAwake, 1, __ATOMIC_RELEASE);
    g->screen.up = true;
    const surface_dp_screen_watcher watcher = gWatcher;
    void *const ctx = gWatcherCtx;
    IOLockUnlock(gScreenLock);
    IOLog("Surface DP: port %u: the picture is black and stays; macOS is told of the display (%u of its %u identity blocks)\n", n, is.edid_bytes / 128, p.identity.more_blocks + 1u);
    if (watcher) watcher(1, ctx);
    return true;
}

// Stage 5: macOS has switched its screen off or on (gScreenAwake), and the thread follows. Off: the picture and the link down, the
// display stays macOS's (nobody is told). On: lit again, twice tried, from the buffer macOS named last; a display that does not
// light is gone for macOS, and the port is as after a pulled cable, so that the next report asks again.
void screenPower(unsigned n)
{
    Port &p = g->port[n];
    const bool wanted = __atomic_load_n(&gScreenAwake, __ATOMIC_ACQUIRE) != 0 && gDarkLooks < 3;
    if (!g->screen.up || g->screen.port != n || wanted == !g->screen.dark) return;
    if (!wanted) {
        IOLockLock(gScreenLock);
        g->screen.dark = true;                              // from here on no buffer change is written to the pipes
        IOLockUnlock(gScreenLock);
        // Told to sleep (SET_POWER, D3, as Linux does before it takes a link down), so that its light goes out at once and not when it
        // has given up waiting for a picture.
        const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
        const uint8_t rest = 2;
        const bool told = put(io, p, 0x600, &rest, 1);
        g->screen.keeping = true;
        down(n, true);
        g->screen.keeping = false;
        p.lit = false;
        ++g->screen.naps;
        IOLog("Surface DP: port %u: macOS switches its screen off: the picture and the link are down, the display told to sleep %d, it stays macOS's (time %u)\n", n, told, g->screen.naps);
        return;
    }
    const struct surface_typec_plan plan = g->screen.plan;  // the lanes as they were when it was lit: a sleeping display may say nothing of itself
    const uint64_t from = mach_absolute_time();
    bool lit = false;
    for (unsigned attempt = 0; attempt < 2 && !lit && plan.lanes; ++attempt) {
        p.memory.address = static_cast<uint32_t>(dpu::kSpare + static_cast<uint64_t>(g->screen.showing) * g->screen.bytes);
        p.memory.stride = g->screen.is.stride;
        p.memory.pair = g->screen.pair;
        p.memory.on = true;
        lit = light(n, plan, g->screen.picture, g->screen.pair, g->screen.pair, true);
        p.memory.on = false;
        if (!lit) {
            g->screen.keeping = true;
            down(n, true);
            g->screen.keeping = false;
        }
    }
    p.lit = lit;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - from, &ns);
    if (!lit) {
        IOLog("Surface DP: port %u: macOS switches its screen on and the display does NOT light again: it is gone for macOS\n", n);
        down(n, false);
        surface_usb3_dp_off(n);
        p.asked = p.known = false;
        // Nobody pulled the cable, so no report may come: it is looked at again from the start, as a display just plugged in, three times.
        p.again = ++gRelit <= 3;
        return;
    }
    gRelit = 0;
    (void)received(n, 1000);
    // The buffer macOS names now (it may have named another while the link came up), and from here on its changes are written again.
    IOLockLock(gScreenLock);
    const Window &u = g->dpu;
    const uint32_t address = static_cast<uint32_t>(dpu::kSpare + static_cast<uint64_t>(g->screen.showing) * g->screen.bytes);
    u.write(dpu::kPipe[kPipeOurs] + dpu::kSsppSrc0Addr, address, &g->screen.faults);
    if (g->screen.pair) u.write(dpu::kPipe[kPipeRight] + dpu::kSsppSrc0Addr, address, &g->screen.faults);
    u.write(dpu::kCtl[kPath] + dpu::kCtlFlush, screenBits(), &g->screen.faults);
    g->screen.dark = false;
    IOLockUnlock(gScreenLock);
    IOLog("Surface DP: port %u: macOS switches its screen on: lit again from buffer %u in %llu ms\n", n, g->screen.showing, static_cast<unsigned long long>(ns / 1000000));
}

// The display processor's picture shown in both ways the controller can take it, with colours the eye can tell apart: one pixel a
// tick with the mixer's three components one after the other, then two pixels a tick with all of them, a quarter of them, and all
// again. Four seconds a colour. Of each way the log has how fast the interface ends frames (its own count), what is left of the
// word that made the path take the settings, and what the display says. 1: one of them stays. 0: neither came, all of it is down.
bool fedShow(unsigned n, const struct surface_typec_plan &plan, const surface_dp_picture &small)
{
    Port &p = g->port[n];
    const Window &u = g->dpu;
    if (!g->dpu.at && !g->dpu.open(surfaceLook::kDpu, 0x93000)) {
        IOLog("Surface DP: port %u: the display processor could not be mapped\n", n);
        return false;
    }
    look4();
    const surface_dp_aux_io io = {reinterpret_cast<void *>(static_cast<uintptr_t>(n)), ioRead, ioWrite, ioWait};
    const uint8_t on = 1;
    static const uint16_t kColours[2][3][3] = {{{0x3ff, 0, 0}, {0, 0x3ff, 0}, {0, 0, 0x3ff}}, {{0x3ff, 0x3ff, 0x3ff}, {0x100, 0x100, 0x100}, {0x3ff, 0x3ff, 0x3ff}}};
    bool good[2] = {};
    for (unsigned wide = 0; wide < 2; ++wide) {
        if (wide) down(n, true);
        IOLog("Surface DP: port %u: the display processor's picture, %s\n", n, wide ? "two pixels a clock tick" : "one pixel a clock tick");
        p.lit = light(n, plan, small, wide, wide, true);
        if (!p.lit) continue;
        (void)received(n, 1000);
        (void)put(io, p, 0x270, &on, 1);                            // the display sums frames from here on
        const uint32_t pace = fedPace(n);
        bool holds = true;
        for (unsigned c = 0; c < 3; ++c) {
            colour(n, kColours[wide][c][0], kColours[wide][c][1], kColours[wide][c][2]);
            IOSleep(4000);
            holds = sums(n, "the display processor's colour", c + 1) && holds;
            IOLog("Surface DP: port %u: colour %u: the interface has ended %u frames, is at line %u, status %x; left to take %x\n", n, c + 1,
                  u.read(dpu::kInterface1 + dpu::kIntfFrameCount, &p.faults), u.read(dpu::kInterface1 + dpu::kIntfLineCount, &p.faults), u.read(dpu::kInterface1 + dpu::kIntfStatus, &p.faults),
                  u.read(dpu::kCtl[kPath] + dpu::kCtlFlush, &p.faults));
        }
        good[wide] = holds && !p.faults && pace * 100ull >= p.refresh * 95ull && pace * 100ull <= p.refresh * 105ull;
        IOLog("Surface DP: port %u: the display processor's picture, %s: the interface ends %u.%03u frames a second, the picture's rate is %u.%03u; the link %s: %s\n", n,
              wide ? "two pixels a tick" : "one pixel a tick", pace / 1000, pace % 1000, p.refresh / 1000, p.refresh % 1000, holds ? "holds" : "does NOT hold", good[wide] ? "runs" : "does NOT run");
    }
    const int stays = good[0] ? 0 : good[1] ? 1 : -1;
    if (stays != 1 || !p.lit) {
        down(n, true);
        if (stays < 0) {
            IOLog("Surface DP: port %u: the display processor's picture ran in neither way: back to the controller's own\n", n);
            return false;
        }
        p.lit = light(n, plan, small, stays, stays, true);
        if (!p.lit) {
            down(n, true);
            return false;
        }
        (void)received(n, 1000);
    }
    IOLog("Surface DP: port %u: the display processor's picture stays, %s\n", n, stays ? "two pixels a tick" : "one pixel a tick");
    (void)steady(n, 6 + static_cast<unsigned>(stays));
    blocks(n ? "port 1" : "port 0", g->controller[n], true, true, &p.faults);
    registers(n, 0x200);
    return true;
}

// Whether a is the better picture to work on: one of 50 a second or more before any slower one, then the one with more pixels, then
// the faster one.
bool better(const surface_dp_picture &a, const surface_dp_picture &b)
{
    const bool smooth = a.refresh_mhz >= 50000, other = b.refresh_mhz >= 50000;
    if (smooth != other) return smooth;
    const uint32_t points = static_cast<uint32_t>(a.width) * a.height, others = static_cast<uint32_t>(b.width) * b.height;
    return points != others ? points > others : a.refresh_mhz > b.refresh_mhz;
}
// The best of the display's pictures that `lanes` lanes at this rate carry and this can show; p.pictures: none.
unsigned bestPicture(const Port &p, uint32_t rate, unsigned lanes)
{
    unsigned best = p.pictures;
    for (unsigned k = 0; rate && k < p.pictures; ++k) {
        const surface_dp_picture &m = p.picture[k];
        if (m.interlaced || m.width < 1024 || m.width > 2 * dpu::kMixerWidth || (m.width > dpu::kMixerWidth && (m.width & 3)) || !surface_dp_fits(m.pixel_khz, rate, lanes)) continue;
        if (best == p.pictures || better(m, p.picture[best])) best = k;
    }
    return best;
}

void show(unsigned n, const struct surface_typec_plan &plan)
{
    Port &p = g->port[n];
    if (!p.pictures || p.picture[0].interlaced) {
        IOLog("Surface DP: port %u: no preferred picture this can send (%u named): nothing shown\n", n, p.pictures);
        return;
    }
    // A link with fewer lanes than the preferred picture needs (a dock: two): the best one it carries takes its place. First at
    // the faster rate of the display's longer list, when it has one and that buys a better picture; then at the plain one.
    const unsigned lanes = p.abilities.lanes < plan.lanes ? p.abilities.lanes : plan.lanes;
    const uint32_t plainRate = surface_dp_rate_of(p.abilities.rate), fastRate = p.faster ? surface_dp_rate_of(p.faster) : 0;
    if (!surface_dp_fits(p.picture[0].pixel_khz, plainRate, lanes)) {
        const unsigned plain = bestPicture(p, plainRate, lanes), fast = bestPicture(p, fastRate, lanes);
        if (surface_dp_stage >= 5 && !surface_dp_try && gWatcher && fast < p.pictures && (plain >= p.pictures || better(p.picture[fast], p.picture[plain]))) {
            const uint8_t code = p.abilities.rate;
            const surface_dp_picture chosen = p.picture[fast];
            IOLog("Surface DP: port %u: %u lanes at %u.%02u Gbit/s do not carry %u x %u: tried first: %u x %u at %u.%03u Hz at %u.%02u Gbit/s\n", n, lanes, plainRate / 100, plainRate % 100,
                  p.picture[0].width, p.picture[0].height, chosen.width, chosen.height, chosen.refresh_mhz / 1000, chosen.refresh_mhz % 1000, fastRate / 100, fastRate % 100);
            p.picture[fast] = p.picture[0];
            p.picture[0] = chosen;
            p.abilities.rate = p.faster;
            if (screenUp(n, plan, chosen)) return;
            p.abilities.rate = code;
            p.picture[0] = p.picture[fast];
            p.picture[fast] = chosen;
        }
        const surface_dp_picture chosen = plain < p.pictures ? p.picture[plain] : kPlain;
        if (!surface_dp_fits(chosen.pixel_khz, plainRate, lanes)) {
            IOLog("Surface DP: port %u: %u lanes at %u.%02u Gbit/s carry none of the display's pictures: nothing shown\n", n, lanes, plainRate / 100, plainRate % 100);
            return;
        }
        IOLog("Surface DP: port %u: %u lanes at %u.%02u Gbit/s: %u x %u at %u.%03u Hz is the best picture they carry\n", n, lanes, plainRate / 100, plainRate % 100, chosen.width,
              chosen.height, chosen.refresh_mhz / 1000, chosen.refresh_mhz % 1000);
        if (plain < p.pictures) p.picture[plain] = p.picture[0];
        p.picture[0] = chosen;
    }
    // The small picture: the largest the display itself names up to 300 MHz (build c1fcf88: this display does not take 1920 x 1080
    // in another timing than its own); 1920 x 1080 at 60 Hz as every display knows it for one that names none.
    surface_dp_picture small = kPlain;
    uint32_t best = 0;
    for (unsigned k = 1; k < p.pictures; ++k) {
        const surface_dp_picture &m = p.picture[k];
        if (m.interlaced || m.pixel_khz > 300000 || m.pixel_khz <= best || m.width < 1024 || m.width > dpu::kMixerWidth || !surface_dp_fits(m.pixel_khz, plainRate, lanes)) continue;
        best = m.pixel_khz;
        small = m;
    }
    enum { kWays = 5 };
    const Way ways[kWays] = {{&small, false, false, "the small picture, one pixel a clock tick (the measuring one)"},
                             {&p.picture[0], true, true, "the preferred picture, two pixels a tick, the generator counting half the widths"},
                             {&small, true, true, "the small picture, two pixels a tick, the generator counting half the widths"},
                             {&p.picture[0], false, false, "the preferred picture, one pixel a tick"},
                             {&p.picture[0], true, false, "the preferred picture, two pixels a tick, the generator counting whole widths"}};
    const unsigned only = surface_dp_try >= 1 && surface_dp_try <= kWays ? static_cast<unsigned>(surface_dp_try) : 0;
    p.watched = 0;
    if (!only && surface_dp_try != 9) {                     // 8: as 0, without the picture from memory
        // What a plugged-in display gets without being asked for anything else. Stage 4: the display processor's picture. Stage 3, or
        // when that did not come: the controller's own in the way known to work, at once (the preferred picture with two pixels a
        // tick; the small one with one pixel a tick when the link cannot carry that).
        if (surface_dp_stage >= 5 && !surface_dp_try && gWatcher && screenUp(n, plan, small)) return;
        if (surface_dp_stage >= 4 && ((surface_dp_try != 8 && memShow(n, plan, small)) || fedShow(n, plan, small))) return;
        unsigned stays = 2;
        p.lit = light(n, plan, *ways[1].picture, true, true, false);
        if (!p.lit) {
            down(n, true);
            stays = 1;
            p.lit = light(n, plan, small, false, false, false);
        }
        if (p.lit && p.sourceKhz && p.sourceRate == p.rate) {
            (void)received(n, 1000);
            IOLog("Surface DP: port %u: way %u stays: the controller's own picture, as it is known to work (kern.surface_dp_try=9: the five ways in turn, with the measuring)\n", n, stays);
            (void)steady(n, stays);
            registers(n, 0x200);
            return;
        }
        // No picture, or a link rate at which the PHY's output for the pixel clock has not been measured on this machine: the five
        // ways in turn, which measure it.
        IOLog("Surface DP: port %u: %s: the five ways in turn, with the measuring\n", n, p.lit ? "the PHY's output for the pixel clock is not known at this link rate" : "the known picture did not come up");
        down(n, true);
    }
    int came[kWays] = {kNotSent, kNotSent, kNotSent, kNotSent, kNotSent};
    Pace q;

    // Each way in turn. Until it is known what the PHY's output for the pixel clock really is, every way is also a measurement: the
    // frames a second are the clock over the frame's size in clock ticks, whatever the way (with two pixels a tick and whole widths a
    // frame is twice as long). The controller's own count where it has one; the display's count of frames where the controller's
    // word shows no frame ends, which is what the device does (build ae88bae: 0 frames ended in every way, and the display counted
    // 30 a second where 60 were set, 15 where 30 were, with the plug either way). Once measured as another part of Linux's number,
    // the ways start again from the first.
    for (unsigned k = 0; k < kWays; ++k) {
        if (k && only && only != k + 1) continue;
        if (k) down(n, true);
        came[k] = look(n, plan, ways[k], k + 1, &q);
        if (came[k] == kNotSent) {
            if (k) continue;
            down(n, true);
            IOLog("Surface DP: port %u: the measuring way did not come up: nothing shown\n", n);
            return;
        }
        if (!(p.sourceKhz && p.sourceRate == p.rate)) {
            const uint32_t pace = q.mhz ? q.mhz : q.display, set = ways[k].wide && !ways[k].halved ? p.refresh / 2 : p.refresh;
            if (!q.mhz && q.display) IOLog("Surface DP: port %u: the controller's status word shows no frame ends: the display's count of frames is gone by\n", n);
            if (paceTells(n, pace, set) > 0) {              // another part of Linux's number: the ways start again with it
                down(n, true);
                for (int &c : came) c = kNotSent;
                k = static_cast<unsigned>(-1);
                continue;
            }
        }
        IOSleep(2000);                                      // for the eye: every way is on the screen for some seconds
    }

    // The one that stays.
    static const uint8_t kOrder[kWays] = {1, 0, 2, 3, 4};
    unsigned stays = only ? only - 1 : 0;
    bool whole = false;
    for (unsigned k = 0; k < kWays && !whole && !only; ++k) {
        if (came[kOrder[k]] != kStill) continue;
        stays = kOrder[k];
        whole = true;
    }
    if (only) whole = came[stays] == kStill;
    IOLog("Surface DP: port %u: ways 1 to %u: %d %d %d %d %d (1 a whole picture arrives, 0 what arrives changes, -1 not sent). Way %u stays%s\n", n, static_cast<unsigned>(kWays), came[0],
          came[1], came[2], came[3], came[4], stays + 1, whole ? ": a whole picture arrives with it" : only ? " as asked" : ": none gave a whole picture, this is the plainest");
    down(n, true);
    if (look(n, plan, ways[stays], stays + 1, &q) == kNotSent) {
        down(n, true);
        return;
    }
    blocks(n ? "port 1" : "port 0", g->controller[n], true, true, &p.faults);
    // The rest of the picture block, twice a tenth of a second apart: a word that moves there would be the generator's own count of
    // lines or frames, which its status word does not give. And the display's state with its counts of symbol errors on each lane.
    for (unsigned twice = 0; twice < 2; ++twice) {
        char text[7 * 9];
        words(text, g->controller[n], kPicture + 0x80, 7, &p.faults);
        IOLog("Surface DP: port %u: picture block at 80, look %u: %s\n", n, twice + 1, text);
        IOSleep(100);
    }
    registers(n, 0x200);
    registers(n, 0x210);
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
        // A display macOS has switched off may take its "there" signal away while it sleeps. With the plug still in and the port
        // still DisplayPort's it stays macOS's display; whether it lights again shows when macOS switches the screen on.
        if (p.asked && g->screen.up && g->screen.dark && g->screen.port == n && r.display && r.orientation != SURFACE_TYPEC_NO_PLUG) {
            if (fresh) IOLog("Surface DP: port %u: the display says it is not there while macOS has its screen switched off, the plug still in: it stays macOS's display\n", n);
            return;
        }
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
        !g->controller[0].open(kController[0], 0x3000) || !g->controller[1].open(kController[1], 0x3000)) {
        IOLog("Surface DP: registers or shared memory cannot be mapped: not started\n");
        thread_terminate(current_thread());
    }
    g->walked = 0x3ff;                  // kinds 0 to 9 ran on the device (5: the second path, build 8f9c9e2; 6 to 9: the pipe, the unit, the memory, build 47be918)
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
        // While macOS has the screen: what it does with it, every ten seconds for three minutes, then every minute.
        gDarkLooks = !surface_sleep_display_dark() ? 0 : gDarkLooks < 3 ? gDarkLooks + 1 : 3;
        if (g->screen.up) screenPower(g->screen.port);
        if (g->screen.up && !g->screen.dark && turns % 100 == 0 && (g->screen.looks < 18 || turns % 600 == 0) && g->screen.looks < 240) screenLook();
        if (turns == 600 || turns == 1800)                  // a minute and three minutes on: whether anything came at all
            IOLog("Surface DP: after %u minutes: reports %u and %u, other messages %u, malformed %u, sent %u, not sent %u, link messages %u/%u\n", turns / 600, g->port[0].reports,
                  g->port[1].reports, g->others, g->malformed, g->sent, g->unsent, g->link.rx_messages, g->link.tx_messages);
    }
    thread_terminate(current_thread());
}
}  // namespace

// Stage 5: what SurfaceExternalDisplay.cpp asks (surface_dp_screen.h).
extern "C" void surface_dp_screen_watch(surface_dp_screen_watcher watcher, void *ctx)
{
    if (!gScreenLock) return;
    IOLockLock(gScreenLock);
    gWatcher = watcher;
    gWatcherCtx = ctx;
    IOLockUnlock(gScreenLock);
}

extern "C" int surface_dp_screen_get(struct surface_dp_screen *out)
{
    if (!g || !gScreenLock || !out) return 0;
    IOLockLock(gScreenLock);
    const bool up = g->screen.up;
    if (up) *out = g->screen.is;
    IOLockUnlock(gScreenLock);
    return up;
}

extern "C" void *surface_dp_screen_buffer(unsigned which)
{
    if (!g || !g->screen.up || !g->canvas || which >= g->screen.buffers) return nullptr;
    return const_cast<uint8_t *>(reinterpret_cast<volatile uint8_t *>(g->canvas)) + static_cast<uint64_t>(which) * g->screen.bytes;
}

// The pipes read this buffer from the display processor's next frame on: their address, and the path's word that makes it take them.
extern "C" int surface_dp_screen_show(unsigned which)
{
    if (!g || !gScreenLock) return 0;
    int told = 0;
    IOLockLock(gScreenLock);
    if (g->screen.up && which < g->screen.buffers) {
        g->screen.showing = which;
        if (!g->screen.dark) {                              // a screen switched off keeps the name for when it is lit again
            const Window &u = g->dpu;
            const uint32_t address = static_cast<uint32_t>(dpu::kSpare + static_cast<uint64_t>(which) * g->screen.bytes);
            u.write(dpu::kPipe[kPipeOurs] + dpu::kSsppSrc0Addr, address, &g->screen.faults);
            if (g->screen.pair) u.write(dpu::kPipe[kPipeRight] + dpu::kSsppSrc0Addr, address, &g->screen.faults);
            u.write(dpu::kCtl[kPath] + dpu::kCtlFlush, screenBits(), &g->screen.faults);
        }
        ++g->screen.told;
        told = 1;
    }
    IOLockUnlock(gScreenLock);
    return told;
}

extern "C" int surface_dp_screen_taken(void)
{
    if (!g || !g->screen.up || g->screen.dark) return 1;   // nothing is waited for on a screen switched off
    return !(g->dpu.read(dpu::kCtl[kPath] + dpu::kCtlFlush, &g->screen.faults) & screenBits());
}

extern "C" uint32_t surface_dp_screen_frames(void)
{
    if (!g || !g->screen.up) return 0;
    if (g->screen.dark) return ++g->screen.ticks;           // no frame ends: another number every time, so that nobody waits for one
    return g->dpu.read(dpu::kInterface1 + dpu::kIntfFrameCount, &g->screen.faults);
}

extern "C" void surface_dp_screen_power(int on)
{
    __atomic_store_n(&gScreenAwake, on ? 1 : 0, __ATOMIC_RELEASE);
}

extern "C" void surface_dp_probe(void)
{
    // Without a word: all of it, in every start (2027-01-01, after builds 85d1f10 to 41acc4f on the device); surface-dp=0 is none of it.
    const unsigned wanted = surfaceSwitch("dp", 5);
    if (!wanted) return;
    surface_dp_stage = wanted > 5 ? 5 : static_cast<int>(wanted);
    surface_dp_try = static_cast<int>(surfaceSwitch("dptry", 0));
    if (wanted >= 5) {
        // Stage 5: the screen's service for macOS is made now, while the system starts, so that macOS finds it as it finds the panel's;
        // it has no display until one is plugged in and its picture runs.
        gScreenLock = IOLockAlloc();
        const int made = gScreenLock ? surface_screen_attach() : -9;
        IOLog("Surface DP: the screen for macOS: %s (%d)\n", !made ? "its service is there, without a display yet" : made == 1 ? "this build has none: stage 4 instead" : "NOT made: stage 4 instead",
              made);
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
