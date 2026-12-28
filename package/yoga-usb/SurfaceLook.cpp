// SPDX-License-Identifier: GPL-2.0-only
// Two looks at parts of the chip this port has no driver for yet, for what a driver needs to know (switch peek, bits: 1 the built-in
// screen, 2 the video unit; 4 is the sensors, in SurfaceAudio.cpp). 2026-12-28.
//
//   The screen: the picture is the one the firmware set up, at 60 Hz. Which pipe, path and timing interface make it, what the timing is,
//   how fast it really goes, how the link to the panel is set, and what the panel says it can do (its registers and its list of
//   timings, asked over the link's side channel): whether 90 Hz is another set of timings on the link as it is, or needs the link
//   trained anew. Nothing of the display is written but that side channel's own registers.
//
//   The video unit: Linux describes this chip's video clock block and not the unit itself. The unit is given power and the crystal's
//   slow clock (the owner agreed on 2026-12-28 that a look may do that), its version is read, and everything is put back as it was
//   found, in reverse order. No firmware is loaded, no fast clock is started.
//
// A block that is read while its clock stands still does not answer, and the machine restarts without a word (build dba8f56, the
// external display's controller). So each block's clocks are looked at first, each kind of access is named in the log five seconds before
// it is made, and the video unit comes last, after everything else this start has to show.
//
// Register numbers: SurfaceLookTables.h, generated from Linux.
#include "SurfaceLook.h"
#include "SurfaceLookTables.h"
#include "SurfaceRails.h"
#include "SurfaceSwitch.h"
#include "surface_dp_aux.h"
#include "surface_dp_sink.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>

extern "C" {
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t value, uint64_t *fault_esr);
void surface_look_probe(void);
}

using namespace surfaceLook;
namespace {
uint32_t gFaults;                                           // accesses that did not answer, in the look under way
class Block {
    IOMemoryMap *map = nullptr;
    volatile uint8_t *at = nullptr;
public:
    Block(uint64_t physical, uint32_t bytes)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (map) at = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    }
    ~Block() { if (map) map->release(); }
    explicit operator bool() const { return at != nullptr; }
    uint32_t read(uint32_t offset) const
    {
        uint32_t v = 0;
        uint64_t esr = 0;
        if (yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(at + offset), &v, &esr)) return v;
        ++gFaults;
        return 0xffffffffu;
    }
    void write(uint32_t offset, uint32_t v) const
    {
        uint64_t esr = 0;
        if (!yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(at + offset), v, &esr)) ++gFaults;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};
uint64_t milliseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
void until(uint64_t ms) { while (milliseconds() < ms) IOSleep(static_cast<unsigned>(ms - milliseconds() < 1000 ? ms - milliseconds() : 1000)); }
#define SURFACE_LOOK_NEXT(words) do { IOLog("Surface look: next: " words "\n"); IOSleep(5000); } while (0)

// ---- the built-in screen ------------------------------------------------------------------------------------------------------------------
uint32_t sideRead(void *c, uint32_t at) { return static_cast<const Block *>(c)->read(at); }
void sideWrite(void *c, uint32_t at, uint32_t v) { static_cast<const Block *>(c)->write(at, v); }
void sideWait(void *, uint32_t us) { if (us >= 1000) IOSleep((us + 999) / 1000); else IODelay(us); }

void picture(const char *what, unsigned number, const surface_dp_picture &p)
{
    IOLog("Surface look: screen: panel's %s timing %u: %ux%u at %u.%03u Hz, %u kHz; across %u+%u (front %u, sync %u%s), down %u+%u (front %u, sync %u%s)\n", what, number, p.width, p.height,
          p.refresh_mhz / 1000, p.refresh_mhz % 1000, p.pixel_khz, p.width, p.h_blank, p.h_front, p.h_sync, p.h_positive ? "+" : "-", p.height, p.v_blank, p.v_front, p.v_sync,
          p.v_positive ? "+" : "-");
}
void askPanel(const Block &controller)
{
    static const uint32_t places[] = {0x000, 0x010, 0x100, 0x110, 0x300, 0x310, 0x700, 0x710, 0x720, 0x2200, 0x2210};
    const surface_dp_aux_io io = {const_cast<Block *>(&controller), sideRead, sideWrite, sideWait};
    surface_dp_aux_count count = {};
    uint8_t bytes[128];
    for (const uint32_t place : places) {                   // what it can do, how the link is set, its maker's own page, the panel's page, the longer list
        const uint32_t how = surface_dp_aux(&io, &count, 1, 1, place, bytes, 16, 4);
        if (how) {
            IOLog("Surface look: screen: panel's registers at %x: no answer (%x)\n", place, how);
            if (place == 0) break;
            continue;
        }
        IOLog("Surface look: screen: panel's registers at %x: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", place, bytes[0], bytes[1], bytes[2], bytes[3],
              bytes[4], bytes[5], bytes[6], bytes[7], bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    }
    unsigned more = 0;
    for (unsigned block = 0; block <= more && block < 2; ++block) {
        const uint32_t how = surface_dp_aux_identity(&io, &count, block, bytes);
        if (how) {
            IOLog("Surface look: screen: panel's list, block %u: no answer (%x)\n", block, how);
            break;
        }
        // The block's bytes are not logged as they are: the panel's serial number is among them.
        surface_dp_picture pictures[8];
        const unsigned found = surface_dp_pictures(bytes, block != 0, pictures, 8);
        for (unsigned n = 0; n < found; ++n) picture(block ? "further" : "own", n + 1, pictures[n]);
        if (block) {
            IOLog("Surface look: screen: panel's second block: kind %x, %u timings\n", bytes[0], found);
            continue;
        }
        struct surface_dp_identity id;
        surface_dp_identity(bytes, &id);
        uint32_t low = 0, high = 0;
        const int range = surface_dp_rates(bytes, &low, &high);
        IOLog("Surface look: screen: panel's list: %s, maker %s, product %x, version %u.%u, %u timings, rates %u to %u Hz%s, %u blocks more\n", id.valid ? "whole" : "damaged", id.maker, id.product,
              id.version, id.revision, found, low, high, range ? "" : " (none named)", id.more_blocks);
        more = id.valid ? id.more_blocks : 0;
    }
    IOLog("Surface look: screen: side channel: %u questions, %u answered, %u timeouts, %u put off, %u refused, %u faults, %u silent, %u resets\n", count.requests, count.done, count.timeouts,
          count.deferred, count.refused, count.faults, count.silent, count.resets);
}
void screen()
{
    gFaults = 0;
    SURFACE_LOOK_NEXT("the display clock block (read before by the external display's look)");
    const Block clocks(kDispcc, 0x10000), top(kMdss, 0x1000), dpu(kDpu, 0x93000), controller(kDp3, 0x2000);
    if (!clocks || !top || !dpu || !controller) {
        IOLog("Surface look: screen: a block cannot be mapped\n");
        return;
    }
    const uint32_t bus = clocks.read(kDispAhb), core = clocks.read(kDispMdp), power = clocks.read(kDispPower), power2 = clocks.read(kDispPower + 4), aux = clocks.read(kDispAux),
                   link = clocks.read(kDispLink), linkBus = clocks.read(kDispLinkBus), pixel = clocks.read(kDispPixel);
    IOLog("Surface look: screen: clocks: bus=%x core=%x (source %x) power=%x/%x side channel=%x link=%x/%x pixels=%x (source %x, m %x n %x d %x), %u not read\n", bus, core,
          clocks.read(kDispMdpSource + 4), power, power2, aux, link, linkBus, pixel, clocks.read(kDispPixelSource + 4), clocks.read(kDispPixelSource + 8), clocks.read(kDispPixelSource + 12),
          clocks.read(kDispPixelSource + 16), gFaults);
    if (gFaults || !runs(bus) || !runs(core)) {
        IOLog("Surface look: screen: the display block's clocks do not all run: it is not read\n");
        return;
    }
    SURFACE_LOOK_NEXT("the display block itself (its clocks run): version, paths, pipes, timing interface");
    IOLog("Surface look: screen: display block version %x\n", top.read(0));
    for (unsigned n = 0; n < sizeof(kCtls) / sizeof(kCtls[0]) && !gFaults; ++n) {
        const uint32_t interfaces = dpu.read(kCtls[n] + kCtlIntf), pipes = dpu.read(kCtls[n] + kCtlPipes);
        if (interfaces || pipes)
            IOLog("Surface look: screen: path %u: top=%x interfaces=%x pipes=%x compression=%x merge=%x\n", n, dpu.read(kCtls[n] + kCtlTop), interfaces, pipes, dpu.read(kCtls[n] + kCtlDsc),
                  dpu.read(kCtls[n] + kCtlMerge));
    }
    for (unsigned n = 0; n < sizeof(kPipes) / sizeof(kPipes[0]) && !gFaults; ++n) {
        const uint32_t address = dpu.read(kPipes[n] + kPipeAddress);
        if (address)
            IOLog("Surface look: screen: pipe %u (at %x): picture at %x, size %x, shown %x, line %x bytes, format %x\n", n, kPipes[n], address, dpu.read(kPipes[n] + kPipeSize),
                  dpu.read(kPipes[n] + kPipeOutSize), dpu.read(kPipes[n] + kPipeStride), dpu.read(kPipes[n] + kPipeFormat));
    }
    const auto at = [&](uint32_t offset) { return dpu.read(kIntf + offset); };
    const uint32_t hsync = at(kIntfHsync), vperiod = at(kIntfVperiod), vstart = at(kIntfVstart), vend = at(kIntfVend), hdisplay = at(kIntfHdisplay), config2 = at(kIntfConfig2);
    const Timing t = timing(hsync, vperiod, vstart, vend, hdisplay, config2);
    IOLog("Surface look: screen: timing interface: on=%x status=%x config=%x/%x hsync=%x period=%x pulse=%x down %x..%x across %x active %x polarity=%x format=%x counting=%x mux=%x\n",
          at(kIntfEnable), at(kIntfStatus), at(kIntfConfig), config2, hsync, vperiod, at(kIntfVpulse), vstart, vend, hdisplay, at(kIntfHactive), at(kIntfPolarity), at(kIntfFormat),
          at(kIntfCountEnable), at(kIntfMux));
    // How fast it goes: its own count of frames over two seconds.
    const uint32_t frames = at(kIntfFrames);
    const uint64_t began = milliseconds();
    IOSleep(2000);
    const uint32_t passed = at(kIntfFrames) - frames;
    const uint64_t took = milliseconds() - began;
    // Should it not count (nobody may have told it to): how often the line it is at jumps back, looked at every millisecond.
    uint32_t wraps = 0, spent = 0;
    if (!passed) {
        const uint64_t from = milliseconds();
        for (uint32_t before = at(kIntfLine); milliseconds() - from < 2000 && !gFaults; IOSleep(1)) {
            const uint32_t line = at(kIntfLine);
            wraps += line < before;
            before = line;
        }
        spent = static_cast<uint32_t>(milliseconds() - from);
    }
    if (spent) IOLog("Surface look: screen: it counts no frames; its line jumped back %u times in %u ms\n", wraps, spent);
    IOLog("Surface look: screen: picture %ux%u of %ux%u; %u frames in %llu ms: %u.%u Hz; line now %u (%u not read)\n", t.width, t.height, t.across, t.down, passed, took,
          static_cast<unsigned>(took ? passed * 1000ull / took : 0), static_cast<unsigned>(took ? passed * 10000ull / took % 10 : 0), at(kIntfLine), gFaults);
    if (gFaults || !runs(aux) || !runs(link) || !runs(linkBus)) {
        IOLog("Surface look: screen: the panel's link clocks do not all run: its controller is not read\n");
        return;
    }
    SURFACE_LOOK_NEXT("the panel's own DisplayPort controller (its clocks run), read only");
    const uint32_t channel = controller.read(0x230), m = controller.read(kDpMvid), n = controller.read(kDpNvid), total = controller.read(kDpTotal);
    IOLog("Surface look: screen: panel's controller: version %x, status %x/%x, side channel %x; main link=%x setup=%x m=%x n=%x total=%x start=%x sync=%x active=%x misc=%x (%u not read)\n",
          controller.read(0), controller.read(0x20), controller.read(0x24), channel, controller.read(kDpMainLink), controller.read(kDpSetup), m, n, total, controller.read(kDpStart),
          controller.read(kDpSync), controller.read(kDpActive), controller.read(kDpMisc), gFaults);
    static const uint32_t rates[] = {0x06, 0x0a, 0x14, 0x1e};
    for (const uint32_t rate : rates) {
        const uint32_t khz = pixelClock(rate, m, n), hz = refresh(khz, total & 0xffff, total >> 16);
        if (hz) IOLog("Surface look: screen: if the link's rate is %u.%02u Gbit/s: %u kHz of pixels, %u.%u Hz\n", rate * 27 / 100, rate * 27 % 100, khz, hz / 1000, hz / 100 % 10);
    }
    if (gFaults || !(channel & 1)) {
        IOLog("Surface look: screen: the side channel is off: the panel is not asked\n");
        return;
    }
    SURFACE_LOOK_NEXT("asking the panel over the link's side channel (questions only; the picture's link is not touched)");
    askPanel(controller);
}

// ---- the video unit -----------------------------------------------------------------------------------------------------------------------
struct Undo { const Block *block; uint32_t at, was; bool power; };
Undo gUndo[10];
unsigned gUndoCount, gChip;                                 // the first gChip of them are the bus and the crystal clock the clock block needs

bool clockOn(const Block &b, uint32_t at, const char *name, bool must = true)
{
    const uint32_t was = b.read(at);
    if (!(was & 1) && gUndoCount < sizeof(gUndo) / sizeof(gUndo[0])) {
        gUndo[gUndoCount++] = {&b, at, was, false};
        b.write(at, was | 1);
    }
    uint32_t now = b.read(at);
    for (unsigned n = 0; n < 200 && !runs(now) && !gFaults; ++n) {
        IODelay(10);
        now = b.read(at);
    }
    IOLog("Surface look: video: %s: was %x, is %x%s\n", name, was, now, runs(now) ? "" : must ? ": it does not run" : ": says nothing of running, as Linux expects of it");
    return !gFaults && (must ? runs(now) : now & 1);
}
void putBack(unsigned down)
{
    while (gUndoCount > down) {
        const Undo &u = gUndo[--gUndoCount];
        u.block->write(u.at, u.was);
        if (u.power) for (unsigned n = 0; n < 500 && powered(u.block->read(u.at + 4)); ++n) IODelay(10);
    }
}
bool unit(const Block &gcc, const Block &clocks)
{
    IOLog("Surface look: video: the chip's clocks as found: bus %x, crystal %x, memory %x\n", gcc.read(kGccVideoAhb), gcc.read(kGccVideoXo), gcc.read(kGccVideoAxi0c));
    const bool both = clockOn(gcc, kGccVideoAhb, "bus clock") && clockOn(gcc, kGccVideoXo, "crystal clock");
    gChip = gUndoCount;
    if (!both) return false;
    SURFACE_LOOK_NEXT("the video clock block (its bus clock runs)");
    IOLog("Surface look: video: clock block as found: bus %x sleep %x crystal %x; controller %x/%x, power %x/%x; core 0 %x, power %x/%x; core 1 %x, power %x/%x; source %x/%x, pll %x (%u not read)\n",
          clocks.read(kVideoAhb), clocks.read(kVideoSleep), clocks.read(kVideoXo), clocks.read(kVideoCtl), clocks.read(kVideoCtlFree), clocks.read(kVideoCtlPower),
          clocks.read(kVideoCtlPower + 4), clocks.read(kVideoCore0), clocks.read(kVideoCore0Power), clocks.read(kVideoCore0Power + 4), clocks.read(kVideoCore1),
          clocks.read(kVideoCore1Power), clocks.read(kVideoCore1Power + 4), clocks.read(kVideoSource), clocks.read(kVideoSource + 4), clocks.read(0), gFaults);
    if (gFaults) return false;
    // The block's own bus clock is not this side's to switch: on the device (build bbe8316, boot 46) it read 8000000 before and after bit 0
    // was written, that is, not asked for here and yet not off (bit 31 is "off"), and the look stopped there for nothing. Not off is
    // enough, and then it is not written.
    const uint32_t bus = clocks.read(kVideoAhb);
    if (!(bus >> 31)) IOLog("Surface look: video: clock block's bus clock: %x: it is not off, and is left as it is\n", bus);
    else if (!clockOn(clocks, kVideoAhb, "clock block's bus clock")) return false;
    if (!clockOn(clocks, kVideoXo, "clock block's crystal clock")) return false;
    const uint32_t was = clocks.read(kVideoCtlPower);
    if (was & 1) {
        gUndo[gUndoCount++] = {&clocks, kVideoCtlPower, was, true};
        clocks.write(kVideoCtlPower, was & ~1u);
    }
    uint32_t second = clocks.read(kVideoCtlPower + 4);
    for (unsigned n = 0; n < 1000 && !powered(second) && !gFaults; ++n) {
        IODelay(10);
        second = clocks.read(kVideoCtlPower + 4);
    }
    IOLog("Surface look: video: the controller's power: was %x, is %x/%x%s\n", was, clocks.read(kVideoCtlPower), second, powered(second) ? "" : ": it does not come up");
    if (gFaults || !powered(second)) return false;
    if (!clockOn(gcc, kGccVideoAxi0c, "memory clock", false) || !clockOn(clocks, kVideoCtlFree, "controller's free clock") || !clockOn(clocks, kVideoCtl, "controller's clock")) return false;
    // In front of the clock block, as on every chip with this layout that Linux describes: an assumption, which is why it is named here.
    constexpr uint64_t base = kVideocc - 0xf0000;
    IOLog("Surface look: next: the video unit itself, expected at %llx: its wrapper's first words (power and clocks run)\n", base);
    IOSleep(5000);
    const Block wrapper(base + kVideoWrapper, 0x1000);
    if (!wrapper) return false;
    const uint32_t version = wrapper.read(0);
    IOLog("Surface look: video: THE UNIT: version %x (%u.%x step %x), words %x %x %x %x, power %x, clocks %x (%u not read)\n", version, version >> 28 & 7, version >> 16 & 0xfff, version & 0xffff,
          wrapper.read(4), wrapper.read(8), wrapper.read(0xc), wrapper.read(0x10), wrapper.read(kVideoWrapperPower - kVideoWrapper), wrapper.read(kVideoWrapperClock - kVideoWrapper), gFaults);
    return !gFaults;
}
void video()
{
    gFaults = gUndoCount = gChip = 0;
    SURFACE_LOOK_NEXT("the video unit's bus clock in the chip's clock block, and its supply asked for");
    const int level = surface_level_on("mxc.lvl", 256);     // the level the cameras ask for; the other supply it needs (mmcx) is the display's, which is on
    const Block gcc(kGcc, 0x1f9000), clocks(kVideocc, 0x10000);
    if (level || !gcc || !clocks) IOLog("Surface look: video: supply %d, mapped %u %u: nothing touched\n", level, unsigned(bool(gcc)), unsigned(bool(clocks)));
    else {
        const bool seen = unit(gcc, clocks);
        const unsigned changed = gUndoCount;
        const uint32_t faults = gFaults;
        gFaults = 0;
        putBack(gChip);
        // The clock block is read once more while its bus clock still runs, and not after that.
        if (runs(gcc.read(kGccVideoAhb)))
            IOLog("Surface look: video: as it is left: power %x/%x, controller %x/%x\n", clocks.read(kVideoCtlPower), clocks.read(kVideoCtlPower + 4), clocks.read(kVideoCtl), clocks.read(kVideoCtlFree));
        putBack(0);
        IOLog("Surface look: video: %s (%u not read); %u things that were switched on are off again: bus %x, crystal %x, memory %x (%u not read)\n", seen ? "seen" : "stopped", faults, changed,
              gcc.read(kGccVideoAhb), gcc.read(kGccVideoXo), gcc.read(kGccVideoAxi0c), gFaults);
    }
    if (!level) {
        const int back = surface_level_off("mxc.lvl");
        IOLog("Surface look: video: the supply's request %s (%d)\n", back == 1 ? "stays: the cameras have it too" : back ? "could not be taken back" : "is taken back", back);
    }
}

void body(void *, wait_result_t)
{
    const unsigned wanted = surfaceSwitch("peek");
    if (wanted & 1) {
        until(105000);                                      // after the sound's start and the sensors' look
        screen();
    }
    if (wanted & 2) {
        until(200000);                                      // after the processor's speed (SurfacePerf.cpp, 145 s on): the one of these that could end the start
        video();
    }
    IOLog("Surface look: over\n");
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void surface_look_probe(void)
{
    if (!(surfaceSwitch("peek") & 3)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
